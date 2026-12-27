// bigview.cpp - the single large-image slot.
//
// Port of the 3DS bigview.c. The state machine is the same idea
// (want/fetching/post, coalescing, retry-after-failure) with two additions:
// a sample too small to fill the view is replaced by the original once that
// has arrived, and images are decoded on their own thread, because an
// original can take long enough to freeze the controls.

#include "bigview.hpp"

#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <atomic>

#include "app.hpp"
#include "net.hpp"
#include "posts.hpp"
#include "thumbs.hpp"
#include "image.hpp"
#include "platform.hpp"

#define BIG_RETRY_MS  5000 /* was 300 frames at 60fps upstream */
#define BIG_SETTLE_MS 150  /* cursor at rest: drop a download it has left */

static struct
{
    int post;     /* currently loaded, and which post it belongs to */
    int want;     /* what the cursor is asking for */
    int fetching; /* post the in-flight transfer is actually for; want
                     can move underneath it when a request is coalesced */
    bool ready;
    bool failed;
    bool alt;     /* use the second URL: the first failed or is too small */
    bool upgrade; /* post is shown, but a sharper file is still to come */
    uint32_t want_at;  /* ms stamp of the last request */
    uint32_t retry_at; /* ms stamp; failures are retried, not sticky */
    dl_t* dl;
    uint32_t* px;      /* decoded RGBA8 scaled to fit; NULL unless ready */
    int w, h;
} s_big = { -1, -1, -1, false, false, false, false, 0, 0, nullptr, nullptr,
            0, 0 };

/* One decode at a time. The thread only touches its own Job, and the main
   thread leaves that alone until done is set. */
typedef struct
{
    Thread thread;
    bool threaded;
    std::atomic<bool> done;
    bool dropped;  /* the result set it belongs to is gone */
    int post;
    dl_t* dl;      /* finished transfer holding the encoded bytes */
    uint32_t* px;  /* result, NULL if it failed */
    int w, h;
    bool small;    /* had to be enlarged to fill the view */
    char err[64];
} Job;

static Job* s_job = nullptr;

/* enlarged thumbnail shown until the real image is there */
static struct
{
    int post;
    uint32_t* px;
    int w, h;
} s_pre = { -1, nullptr, 0, 0 };

static char s_err[192] = "";

const char* bigview_error(void)
{
    return s_err;
}

/* Forget the held image. post has to go with it: if it kept naming the old
   post, moving away and back would look already loaded and never refetch. */
static void drop_image(void)
{
    free(s_big.px);
    s_big.px = nullptr;
    s_big.ready = false;
    s_big.post = -1;
}

/* The URL to load first, or with alt the other one. NULL if there is none
   (or no different one). */
static const char* pick_url(const Post* p, bool alt)
{
    /* The large view must never silently become a thumbnail. Prefer a real
       sample, then the untouched original/file URL. safebooru's sample:false
       entries often reuse sample_url for the original, so file_url is the
       safer choice in that case. preview_url is only a temporary UI
       fallback (the enlarged thumbnail), never a big-view source. */
    const char* first = p->file;
    const char* second = p->sample;
    if ((p->sample_ok && p->sample[0]) || !p->file[0]) {
        first = p->sample;
        second = p->file;
    }
    if (!url_viewable(first)) { /* a video or WebP original */
        first = second;
        second = "";
    }
    if (!alt)
        return url_viewable(first) ? first : nullptr;
    return url_viewable(second) && strcmp(first, second) ? second : nullptr;
}

/* Loading post failed; s_err already says why. Try the other URL once before
   giving up for BIG_RETRY_MS. A failure for a post the cursor has already
   left says nothing about the one it is on now. */
static void load_failed(int post)
{
    if (post != s_big.want)
        return;
    if (s_big.post == post) {
        /* only the sharper version failed: keep what is on screen */
        s_big.upgrade = false;
        s_err[0] = 0;
        return;
    }
    if (!s_big.alt && pick_url(&posts[post], true)) {
        s_big.alt = true;
        return;
    }
    s_big.alt = false;
    s_big.failed = true;
    s_big.retry_at = platform_now_ms();
}

/* ------------------------------------------------------------------ */
/* decoding                                                            */
/* ------------------------------------------------------------------ */

/* Decode + scale to fit the big view box. Peak memory is the full
   resolution decode plus the fitted copy; the former is freed right after. */
static void decode_entry(void* arg)
{
    Job* j = (Job*)arg;
    uint32_t* img = nullptr;
    int w = 0, h = 0;
    if (img_decode_rgba(dl_buf(j->dl), dl_size(j->dl), &img, &w, &h, j->err,
                        sizeof(j->err))) {
        img_fit_dims(w, h, platform_px(BIG_W), platform_px(BIG_H), &j->w,
                     &j->h);
        uint32_t* fitted = (uint32_t*)malloc((size_t)j->w * j->h * 4);
        if (fitted) {
            img_scale_down(img, w, h, fitted, j->w, j->h);
            j->small = w * 10LL < j->w * 9LL; /* >10% short is visible */
        } else {
            snprintf(j->err, sizeof(j->err), "out of memory");
        }
        free(img);
        j->px = fitted;
    }
    j->done.store(true, std::memory_order_release);
}

/* Takes over the finished transfer dl. */
static void start_job(dl_t* dl, int post)
{
    Job* j = (Job*)calloc(1, sizeof(*j));
    if (!j) {
        dl_abort(dl);
        snprintf(s_err, sizeof(s_err), "out of memory");
        load_failed(post);
        return;
    }
    j->done.store(false);
    j->dl = dl;
    j->post = post;
    s_job = j;

    /* Below the main thread's priority, and on another core if this process
       may use it. With no thread at all, decode right here. */
    s32 prio = 0x2C;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    static const int cores[] = { 1, -2 };
    for (int core : cores) {
        if (R_FAILED(threadCreate(&j->thread, decode_entry, j, NULL, 0x40000,
                                  prio + 1, core)))
            continue;
        if (R_SUCCEEDED(threadStart(&j->thread))) {
            j->threaded = true;
            return;
        }
        threadClose(&j->thread);
    }
    decode_entry(j);
}

/* Collect a finished decode; with wait, block until it is finished. */
static void reap_job(bool wait)
{
    Job* j = s_job;
    if (!j || (!wait && !j->done.load(std::memory_order_acquire)))
        return;
    if (j->threaded) {
        threadWaitForExit(&j->thread);
        threadClose(&j->thread);
    }
    s_job = nullptr;
    dl_abort(j->dl);

    if (j->dropped || j->post != s_big.want) {
        free(j->px);
    } else if (j->px) {
        drop_image();
        s_big.px = j->px;
        s_big.w = j->w;
        s_big.h = j->h;
        s_big.post = j->post;
        s_big.ready = true;
        s_big.failed = false;
        s_err[0] = 0;
        /* a sample too small for the view: show it, then get the original */
        const Post* p = &posts[j->post];
        s_big.upgrade = j->small && !s_big.alt &&
                        pick_url(p, false) == p->sample && pick_url(p, true);
        if (s_big.upgrade)
            s_big.alt = true;
    } else {
        snprintf(s_err, sizeof(s_err), "%s", j->err);
        load_failed(j->post);
    }
    free(j);
}

/* the wanted post is being decoded right now */
static bool decoding(void)
{
    return s_job && !s_job->dropped && s_job->post == s_big.want;
}

/* ------------------------------------------------------------------ */
/* public                                                              */
/* ------------------------------------------------------------------ */

void bigview_init(void)
{
}

void bigview_exit(void)
{
    bigview_reset();
    reap_job(true);
}

void bigview_reset(void)
{
    if (s_big.dl)
        dl_abort(s_big.dl);
    if (s_job)
        s_job->dropped = true; /* bigview_pump collects it */
    free(s_big.px);
    memset(&s_big, 0, sizeof(s_big));
    s_big.post = -1;
    s_big.want = -1;
    s_big.fetching = -1;
    free(s_pre.px);
    s_pre.px = nullptr;
    s_pre.post = -1;
    s_err[0] = 0;
}

void bigview_abort(void)
{
    if (s_big.dl) {
        dl_abort(s_big.dl);
        s_big.dl = nullptr;
        s_big.failed = false; /* retry when re-requested */
    }
}

void bigview_request(int post)
{
    if (s_big.want == post)
        return;
    /* A download in flight is left alone here: bigview_pump drops it once
       the cursor rests, which avoids abort churn on fast movement. */
    drop_image();
    s_big.want = post;
    s_big.want_at = platform_now_ms();
    s_big.failed = false;
    s_big.alt = false;
    s_big.upgrade = false;
}

bool bigview_get(int post, const uint32_t** px, int* w, int* h)
{
    if (!s_big.ready || s_big.post != post)
        return false;
    *px = s_big.px;
    *w = s_big.w;
    *h = s_big.h;
    return true;
}

bool bigview_preview(int post, const uint32_t** px, int* w, int* h)
{
    if (s_pre.post != post) {
        const uint32_t* thumb = nullptr;
        int tw = 0, th = 0;
        if (!thumb_get(post, &thumb, &tw, &th))
            return false;
        /* Smoothed once at half size, which is far more than a thumbnail
           holds and quick enough to do between two frames. */
        int pw = 0, ph = 0;
        img_fit_dims(tw, th, platform_px(BIG_W) / 2, platform_px(BIG_H) / 2,
                     &pw, &ph);
        uint32_t* buf = (uint32_t*)malloc((size_t)pw * ph * 4);
        if (!buf)
            return false;
        img_scale_down(thumb, tw, th, buf, pw, ph);
        free(s_pre.px);
        s_pre.px = buf;
        s_pre.w = pw;
        s_pre.h = ph;
        s_pre.post = post;
    }
    *px = s_pre.px;
    *w = s_pre.w;
    *h = s_pre.h;
    return true;
}

bool bigview_busy(void)
{
    return s_big.dl != nullptr || decoding();
}

bool bigview_failed(void)
{
    return s_big.failed;
}

uint32_t bigview_bytes(void)
{
    if (decoding())
        return dl_size(s_job->dl);
    return s_big.dl ? dl_size(s_big.dl) : 0;
}

void bigview_pump(void)
{
    uint32_t now = platform_now_ms();

    reap_job(false);

    if (post_count <= 0 || s_big.want < 0 || s_big.want >= post_count)
        return;

    /* a failure is not permanent: give it a few seconds and try again,
       the same way thumbnails do */
    if (s_big.failed && now - s_big.retry_at >= BIG_RETRY_MS) {
        s_big.failed = false;
        s_err[0] = 0;
    }

    /* An original can take a while. Once the cursor rests somewhere else,
       do not make the new post wait for it. */
    if (s_big.dl && s_big.fetching != s_big.want &&
        now - s_big.want_at >= BIG_SETTLE_MS) {
        dl_abort(s_big.dl);
        s_big.dl = nullptr;
    }

    /* Start a fetch whenever what we hold is not what the cursor wants, or
       is not yet as sharp as it can be. */
    if (!s_big.dl && !s_big.failed && !decoding() &&
        (s_big.want != s_big.post || s_big.upgrade)) {
        char url[NET_URL_CAP];
        const char* cand = pick_url(&posts[s_big.want], s_big.alt);
        if (!cand || !net_resolve_url(cand, url, sizeof(url))) {
            const Post* p = &posts[s_big.want];
            snprintf(s_err, sizeof(s_err), "%s",
                     p->file[0] || p->sample[0]
                         ? "video or unsupported file type"
                         : "no image url");
            load_failed(s_big.want);
            return;
        }
        s_big.dl = dl_start(url, false);
        if (!s_big.dl) {
            snprintf(s_err, sizeof(s_err), "transfer start failed");
            load_failed(s_big.want);
            return;
        }
        s_big.fetching = s_big.want;
        return;
    }

    if (!s_big.dl)
        return;

    int r = dl_pump(s_big.dl);
    if (r == DL_MORE)
        return;
    if (r == DL_DONE && s_big.fetching == s_big.want) {
        if (s_job)
            return; /* an old decode is still running; ours is next */
        if (dl_size(s_big.dl) >= 16) {
            dl_t* dl = s_big.dl;
            s_big.dl = nullptr;
            start_job(dl, s_big.fetching);
            return;
        }
    }

    if (r == DL_TIMEOUT) {
        /* The reaper owns the dl now; drop it without touching it. */
        snprintf(s_err, sizeof(s_err), "download timed out");
    } else {
        snprintf(s_err, sizeof(s_err), "%s",
                 r == DL_DONE ? "empty response" : dl_err(s_big.dl));
        dl_abort(s_big.dl);
    }
    s_big.dl = nullptr;
    load_failed(s_big.fetching);
}
