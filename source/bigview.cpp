// bigview.cpp - the single large-image slot.
//
// Port of the 3DS bigview.c. Same state machine (want/fetching/post,
// coalescing, retry-after-failure); the decode is stb_image + the
// img_scale_down scaler instead of turbojpeg scale factors, and the
// result is a plain malloc'd RGBA8 buffer.

#include "bigview.hpp"

#include <cstdlib>
#include <cstring>
#include <cstdio>

#include "app.hpp"
#include "net.hpp"
#include "posts.hpp"
#include "image.hpp"
#include "platform.hpp"

#define BIG_RETRY_MS 5000 /* was 300 frames at 60fps upstream */

static struct
{
    int post;     /* currently loaded, and which post it belongs to */
    int want;     /* what the cursor is asking for */
    int fetching; /* post the in-flight transfer is actually for; want
                     can move underneath it when a request is coalesced */
    bool ready;
    bool failed;
    uint32_t retry_at; /* ms stamp; failures are retried, not sticky */
    dl_t* dl;
    uint32_t* px;      /* decoded RGBA8 scaled to fit; NULL unless ready */
    int w, h;
} s_big = { -1, -1, -1, false, false, 0, nullptr, nullptr, 0, 0 };

static char s_err[192] = "";

const char* bigview_error(void)
{
    return s_err;
}

void bigview_init(void)
{
}

void bigview_exit(void)
{
    bigview_reset();
}

void bigview_reset(void)
{
    if (s_big.dl) {
        dl_abort(s_big.dl);
        s_big.dl = nullptr;
    }
    free(s_big.px);
    memset(&s_big, 0, sizeof(s_big));
    s_big.post = -1;
    s_big.want = -1;
    s_big.fetching = -1;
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
    /* if a download is in flight, coalesce: just update want, let it
       finish and the next pump will start the new one. Avoids abort churn
       on mass touches. */
    if (s_big.dl) {
        s_big.want = post;
        s_big.failed = false;
        return;
    }
    if (s_big.ready) {
        free(s_big.px);
        s_big.px = nullptr;
        s_big.ready = false;
    }
    s_big.failed = false;
    s_big.want = post;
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

static void build_url(int post, char* out, int outsz)
{
    Post* p = &posts[post];

    /* Only trust sample_url when the provider says it really is a sample.
       safebooru fills it in even for sample:false, where it points at the
       full original - fetching that to paint the big view is both far too
       slow and too big to hold, and it used to surface as
       "http 200" failures on the top screen. */
    const char* cand = (p->sample_ok && p->sample[0]) ? p->sample : nullptr;
    if (!cand)
        cand = p->preview[0] ? p->preview : p->file;

    if (!cand || !cand[0]) {
        out[0] = 0;
        return;
    }
    if (!strncmp(cand, "//", 2))
        snprintf(out, outsz, "https:%s", cand);
    else if (cand[0] == '/')
        snprintf(out, outsz, "https://%s%s", net_host(), cand);
    else
        snprintf(out, outsz, "%s", cand);
}

/* Decode + downscale to fit the big view box. Peak memory is the full
   resolution decode plus the fitted copy; both are freed right after. */
static bool decode_big(const uint8_t* jpg, uint32_t sz,
                       uint32_t** out_px, int* out_w, int* out_h)
{
    uint32_t* img = nullptr;
    int w = 0, h = 0;
    char err[64];
    if (!img_decode_rgba(jpg, sz, &img, &w, &h, err, sizeof(err)))
        return false;

    int dw = 0, dh = 0;
    img_fit_dims(w, h, BIG_W, BIG_H, &dw, &dh);

    uint32_t* fitted = (uint32_t*)malloc((size_t)dw * dh * 4);
    if (!fitted) {
        free(img);
        return false;
    }
    img_scale_down(img, w, h, fitted, dw, dh);
    free(img);

    *out_px = fitted;
    *out_w = dw;
    *out_h = dh;
    return true;
}

bool bigview_busy(void)
{
    return s_big.dl != nullptr;
}

bool bigview_failed(void)
{
    return s_big.failed;
}

uint32_t bigview_bytes(void)
{
    return s_big.dl ? dl_size(s_big.dl) : 0;
}

void bigview_pump(void)
{
    uint32_t now = platform_now_ms();

    if (post_count <= 0 || s_big.want < 0 || s_big.want >= post_count)
        return;

    /* a failure is not permanent: give it a few seconds and try again,
       the same way thumbnails do */
    if (s_big.failed && s_big.want != s_big.post &&
        now - s_big.retry_at >= BIG_RETRY_MS) {
        s_big.failed = false;
        s_err[0] = 0;
    }

    /* Start a fetch whenever what we hold is not what the cursor wants.
       That includes the case where a finished transfer is now stale
       because a request was coalesced onto it - otherwise the image
       for the old post would sit there and block its own replacement. */
    if (!s_big.dl && !s_big.failed && s_big.want != s_big.post) {
        if (s_big.ready) {
            free(s_big.px);
            s_big.px = nullptr;
            s_big.ready = false;
        }
        char url[512];
        build_url(s_big.want, url, sizeof(url));
        if (!url[0]) {
            s_big.failed = true;
            s_big.retry_at = now;
            snprintf(s_err, sizeof(s_err), "no image url");
            return;
        }
        s_big.dl = dl_start(url, false);
        if (!s_big.dl) {
            s_big.failed = true;
            s_big.retry_at = now;
            snprintf(s_err, sizeof(s_err), "transfer start failed");
        } else {
            s_big.fetching = s_big.want;
        }
        return;
    }

    if (s_big.dl) {
        int r = dl_pump(s_big.dl);
        if (r == DL_DONE) {
            long code = dl_code(s_big.dl);
            const uint8_t* buf = dl_buf(s_big.dl);
            uint32_t sz = dl_size(s_big.dl);
            uint32_t* npx = nullptr;
            int nw = 0, nh = 0;
            bool ok = sz >= 16 && decode_big(buf, sz, &npx, &nw, &nh);
            if (ok) {
                free(s_big.px);
                s_big.px = npx;
                s_big.w = nw;
                s_big.h = nh;
                s_err[0] = 0;
            } else {
                snprintf(s_err, sizeof(s_err), "%s (http %ld%s)",
                         dl_err(s_big.dl), code,
                         sz < 16 ? ", empty" : "too large/failed");
            }
            dl_abort(s_big.dl);
            s_big.dl = nullptr;
            /* credit the image to the post this transfer was started
               for, not to want: a request that arrived mid-flight moved
               want on, and attributing these bytes to it would paint the
               previous post's image under the new cursor */
            s_big.post = ok ? s_big.fetching : -1;
            s_big.ready = ok;
            s_big.failed = !ok;
            s_big.retry_at = platform_now_ms();
        } else if (r == DL_TIMEOUT) {
            /* The reaper owns the dl now; drop it without touching it. */
            s_big.dl = nullptr;
            snprintf(s_err, sizeof(s_err), "download timed out");
            s_big.failed = true;
            s_big.retry_at = platform_now_ms();
        } else if (r == DL_ERR) {
            snprintf(s_err, sizeof(s_err), "%s", dl_err(s_big.dl));
            dl_abort(s_big.dl);
            s_big.dl = nullptr;
            s_big.failed = true;
            s_big.retry_at = platform_now_ms();
        }
    }
}