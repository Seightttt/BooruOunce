// thumbs.cpp - thumbnail slot cache: queue, fetch, decode, evict.
//
// Port of the 3DS thumbs.c. The slot state machine is unchanged (12 slots,
// three concurrent transfers, LRU eviction, cursor-first queuing); what
// changed is the decode path: turbojpeg's integral-scale factors are
// replaced by stb_image + img_scale_down, and the per-slot texture becomes
// a plain malloc'd RGBA8 buffer the UI blits directly.

#include "thumbs.hpp"

#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <climits>

#include "app.hpp"
#include "net.hpp"
#include "posts.hpp"
#include "image.hpp"
#include "platform.hpp"

#define MAX_THUMBS 12
/* Wall-clock here is network latency, not bandwidth: a cold TLS connect to
   safebooru costs a few hundred ms, so a page of twelve thumbs is
   dominated by how many handshakes are in flight at once rather than by
   throughput. Three keeps the heap and the per-frame decode budget
   comfortable while cutting page-fill time to roughly a third. */
#define THUMB_CONCURRENT 3
#define THUMB_RETRY_MS   5000 /* was 300 frames at 60fps upstream */
#define THUMB_MAX_TRIES  3    /* give up so page changes can proceed */

typedef enum { T_EMPTY, T_QUEUE, T_ACTIVE, T_READY, T_FAIL } TState;

typedef struct
{
    int post;
    TState st;
    uint32_t stamp; /* ms timestamp for LRU / retry */
    uint8_t tries;  /* consecutive failures; past THUMB_MAX_TRIES this slot
                       stops holding up a page change */
    uint32_t* px;   /* decoded RGBA8, THUMB_MAX_DIM-capped; NULL unless READY */
    int w, h;
    dl_t* dl;
} Slot;

static Slot s_slots[MAX_THUMBS];
static int s_page = -1;

void thumbs_init(void)
{
}

void thumbs_exit(void)
{
    thumbs_reset();
}

void thumbs_reset(void)
{
    for (int i = 0; i < MAX_THUMBS; i++) {
        Slot* s = &s_slots[i];
        if (s->st == T_ACTIVE && s->dl)
            dl_abort(s->dl);
        free(s->px);
        memset(s, 0, sizeof(*s));
    }
    s_page = -1;
}

bool thumb_get(int post, const uint32_t** px, int* w, int* h)
{
    for (int i = 0; i < MAX_THUMBS; i++) {
        Slot* s = &s_slots[i];
        if (s->st == T_READY && s->post == post) {
            s->stamp = platform_now_ms();
            *px = s->px;
            *w = s->w;
            *h = s->h;
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ */

static void build_url(int post, char* out, int outsz)
{
    Post* p = &posts[post];
    if (p->preview[0]) {
        if (!strncmp(p->preview, "//", 2))
            snprintf(out, outsz, "https:%s", p->preview);
        else if (p->preview[0] == '/')
            snprintf(out, outsz, "https://%s%s", net_host(), p->preview);
        else
            snprintf(out, outsz, "%s", p->preview);
        return;
    }
    snprintf(out, outsz,
             "https://%s/thumbnails/%s/thumbnail_%s",
             net_host(), p->directory, p->image);
}

/* Decode + downscale one thumbnail into a fresh slot-owned buffer. */
static bool decode_thumb(const uint8_t* jpg, uint32_t sz,
                         uint32_t** out_px, int* out_w, int* out_h)
{
    uint32_t* img = nullptr;
    int w = 0, h = 0;
    char err[64];
    if (!img_decode_rgba(jpg, sz, &img, &w, &h, err, sizeof(err)))
        return false;

    int dw = 0, dh = 0;
    img_fit_dims(w, h, THUMB_MAX_DIM, THUMB_MAX_DIM, &dw, &dh);

    uint32_t* small = (uint32_t*)malloc((size_t)dw * dh * 4);
    if (!small) {
        free(img);
        return false;
    }
    img_scale_down(img, w, h, small, dw, dh);
    free(img);

    *out_px = small;
    *out_w = dw;
    *out_h = dh;
    return true;
}

static void free_slot(Slot* s)
{
    if (s->st == T_ACTIVE && s->dl)
        dl_abort(s->dl);
    free(s->px);
    memset(s, 0, sizeof(*s));
}

static Slot* alloc_slot(void)
{
    for (int i = 0; i < MAX_THUMBS; i++)
        if (s_slots[i].st == T_EMPTY || s_slots[i].st == T_FAIL)
            return &s_slots[i];

    Slot* victim = nullptr;
    for (int i = 0; i < MAX_THUMBS; i++) {
        Slot* s = &s_slots[i];
        if (s->st == T_ACTIVE)
            continue;
        if (!victim || s->stamp < victim->stamp)
            victim = s;
    }
    if (victim)
        free_slot(victim);
    return victim;
}

static Slot* find_slot(int post)
{
    for (int i = 0; i < MAX_THUMBS; i++)
        if (s_slots[i].post == post && s_slots[i].st != T_EMPTY)
            return &s_slots[i];
    return nullptr;
}

static int count_active(void)
{
    int n = 0;
    for (int i = 0; i < MAX_THUMBS; i++)
        if (s_slots[i].st == T_ACTIVE)
            n++;
    return n;
}

/* the queued slot closest to the cursor, so the selection fills first */
static Slot* pick_queued(int cursor)
{
    Slot* best = nullptr;
    int best_dist = INT_MAX;
    for (int i = 0; i < MAX_THUMBS; i++) {
        Slot* s = &s_slots[i];
        if (s->st != T_QUEUE)
            continue;
        int dist = s->post - cursor;
        if (dist < 0) dist = -dist;
        if (dist < best_dist) {
            best_dist = dist;
            best = s;
        }
    }
    return best;
}

void thumbs_suspend(void)
{
    for (int i = 0; i < MAX_THUMBS; i++) {
        Slot* s = &s_slots[i];
        if (s->st == T_ACTIVE && s->dl) {
            dl_abort(s->dl);
            s->dl = nullptr;
            s->st = T_QUEUE;
        }
    }
}

void thumbs_update(int cursor)
{
    uint32_t now = platform_now_ms();

    if (post_count <= 0)
        return;

    /* current page only */
    int cur_page = (cursor / PAGE_SIZE) * PAGE_SIZE;
    int page_end = cur_page + PAGE_SIZE;
    if (page_end > post_count)
        page_end = post_count;

    /* page changed: abort all downloads and reset page tracking. Ready
       thumbs stay until alloc_slot evicts them one at a time. */
    if (cur_page != s_page) {
        for (int i = 0; i < MAX_THUMBS; i++) {
            Slot* s = &s_slots[i];
            if (s->st == T_ACTIVE && s->dl) {
                dl_abort(s->dl);
                s->dl = nullptr;
                s->st = T_EMPTY;
            }
        }
        s_page = cur_page;
    }

    /* retry failures after a delay, but only a few times: a post that is
       gone for good must eventually stop blocking page changes */
    for (int i = 0; i < MAX_THUMBS; i++) {
        Slot* s = &s_slots[i];
        if (s->st == T_FAIL && s->tries < THUMB_MAX_TRIES &&
            now - s->stamp > THUMB_RETRY_MS)
            s->st = T_QUEUE;
    }

    /* queue missing ones for the current page */
    for (int i = cur_page; i < page_end; i++) {
        if (find_slot(i))
            continue;
        Slot* s = alloc_slot();
        if (!s)
            break;
        memset(s, 0, sizeof(*s));
        s->post = i;
        s->st = T_QUEUE;
        s->stamp = now;
    }

    /* Start transfers, cursor first. These deliberately keep running while
       the big view is fetching: the two are limited by latency, not by
       bandwidth, so serialising them just added the big view's round trip
       to every page fill. */
    while (count_active() < THUMB_CONCURRENT) {
        Slot* nextq = pick_queued(cursor);
        if (!nextq)
            break;
        char url[512];
        build_url(nextq->post, url, sizeof(url));
        nextq->dl = dl_start(url, false);
        nextq->st = nextq->dl ? T_ACTIVE : T_FAIL;
        if (!nextq->dl) {
            nextq->stamp = now;
            nextq->tries++;
        }
    }

    /* Pump every active transfer, but decode at most one image per frame.
       Decoding runs here on the main thread, and while it does nothing
       else happens - including the network pumping inside dl_pump that
       is what actually drives the transfers. A burst of three decodes
       would hitch the frame and stall the transfers that had not landed
       yet. Anything skipped stays DL_DONE and is picked up next frame. */
    bool decoded = false;
    for (int i = 0; i < MAX_THUMBS; i++) {
        Slot* s = &s_slots[i];
        if (s->st != T_ACTIVE || !s->dl)
            continue;
        int r = dl_pump(s->dl);
        if (r == DL_TIMEOUT) {
            /* The reaper owns the dl now; drop the slot without touching
               it. The retry counter keeps a dead host from re-filling the
               queue forever. */
            s->dl = nullptr;
            s->st = T_FAIL;
            s->stamp = platform_now_ms();
            s->tries++;
            continue;
        }
        if (r == DL_ERR) {
            dl_abort(s->dl);
            s->dl = nullptr;
            s->st = T_FAIL;
            s->stamp = platform_now_ms();
            s->tries++;
            continue;
        }
        if (r != DL_DONE || decoded)
            continue;
        decoded = true;
        const uint8_t* buf = dl_buf(s->dl);
        uint32_t sz = dl_size(s->dl);
        bool ok = sz >= 16 &&
                  decode_thumb(buf, sz, &s->px, &s->w, &s->h);
        dl_abort(s->dl);
        s->dl = nullptr;
        s->st = ok ? T_READY : T_FAIL;
        if (!ok) {
            s->stamp = platform_now_ms();
            s->tries++;
        }
    }
}