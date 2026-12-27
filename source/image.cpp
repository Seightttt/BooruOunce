// image.cpp - stb_image decoding + the box-halving/bilinear downscaler.
//
// This translation unit is the ONLY place STB_IMAGE_IMPLEMENTATION lives;
// everything else goes through the img_* wrappers in image.hpp.

#include "image.hpp"

#include <cstdlib>
#include <cstring>
#include <cstdio>

// Only the formats both booru APIs actually serve. An animated GIF is shown
// as its first frame, which is what stb's plain load returns.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_FAILURE_USERMSG
// stb's own PNG parser has a set-but-unused local; not our code to fix.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include "stb_image.h"
#pragma GCC diagnostic pop

//--- decode ---------------------------------------------------------------------

bool img_decode_rgba(const void* data, size_t size, uint32_t** out,
                     int* w, int* h, char* err, int errsz)
{
    *out = nullptr;

    // Cheap header probe first: stb expands straight to w*h*4 bytes, so a
    // 20000x15000 PNG would OOM us before any error path could run.
    int iw = 0, ih = 0, comp = 0;
    if (!stbi_info_from_memory((const unsigned char*)data, (int)size,
                               &iw, &ih, &comp)) {
        if (err) snprintf(err, errsz, "%s", stbi_failure_reason());
        return false;
    }
    if (iw <= 0 || ih <= 0 ||
        (long long)iw * (long long)ih > IMG_MAX_PIXELS) {
        if (err) snprintf(err, errsz, "image too large (%dx%d)", iw, ih);
        return false;
    }

    int dw = 0, dh = 0;
    unsigned char* px = stbi_load_from_memory((const unsigned char*)data,
                                              (int)size, &dw, &dh, nullptr, 4);
    if (!px) {
        if (err) snprintf(err, errsz, "%s", stbi_failure_reason());
        return false;
    }
    // stb gives us RGBA; our framebuffer is 0xAABBGGRR little-endian, i.e.
    // the same byte order as stb's R,G,B,A output. No conversion needed.
    *out = (uint32_t*)px;
    if (w) *w = dw;
    if (h) *h = dh;
    return true;
}

bool img_decode_file(const char* path, uint32_t** out, int* w, int* h,
                     char* err, int errsz)
{
    *out = nullptr;

    FILE* f = fopen(path, "rb");
    if (!f) {
        if (err) snprintf(err, errsz, "cannot open file");
        return false;
    }

    int iw = 0, ih = 0, comp = 0;
    if (!stbi_info_from_file(f, &iw, &ih, &comp)) {
        if (err) snprintf(err, errsz, "%s", stbi_failure_reason());
        fclose(f);
        return false;
    }
    if (iw <= 0 || ih <= 0 ||
        (long long)iw * (long long)ih > IMG_MAX_PIXELS) {
        if (err) snprintf(err, errsz, "image too large (%dx%d)", iw, ih);
        fclose(f);
        return false;
    }
    rewind(f);

    int dw = 0, dh = 0;
    unsigned char* px = stbi_load_from_file(f, &dw, &dh, nullptr, 4);
    fclose(f);
    if (!px) {
        if (err) snprintf(err, errsz, "%s", stbi_failure_reason());
        return false;
    }
    *out = (uint32_t*)px;
    if (w) *w = dw;
    if (h) *h = dh;
    return true;
}

//--- geometry -------------------------------------------------------------------

void img_fit_dims(int sw, int sh, int maxw, int maxh, int* dw, int* dh)
{
    if (sw <= 0 || sh <= 0 || maxw <= 0 || maxh <= 0) {
        *dw = 1;
        *dh = 1;
        return;
    }
    double r = (double)sw / (double)sh;
    int w = maxw;
    int h = (int)((double)maxw / r + 0.5);
    if (h > maxh) {
        h = maxh;
        w = (int)((double)maxh * r + 0.5);
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *dw = w;
    *dh = h;
}

//--- scaling --------------------------------------------------------------------

static inline uint32_t chan_avg4(uint32_t a, uint32_t b, uint32_t c, uint32_t d, int sh)
{
    // average one 8-bit channel position (shift sh) across the 4 pixels
    unsigned sum = ((a >> sh) & 0xFF) + ((b >> sh) & 0xFF) +
                   ((c >> sh) & 0xFF) + ((d >> sh) & 0xFF);
    return (sum >> 2) << sh;
}

static void box_half(const uint32_t* src, int sw, int sh,
                     uint32_t* dst, int dw, int dh)
{
    (void)sh; // rows are consumed in pairs; only dw/dh matter for output
    // dw == sw/2, dh == sh/2; caller guarantees it.
    for (int y = 0; y < dh; y++) {
        const uint32_t* r0 = src + (size_t)(2 * y) * sw;
        const uint32_t* r1 = r0 + sw;
        uint32_t* o = dst + (size_t)y * dw;
        for (int x = 0; x < dw; x++) {
            uint32_t a = r0[2 * x], b = r0[2 * x + 1];
            uint32_t c = r1[2 * x], d = r1[2 * x + 1];
            o[x] = 0xFF000000u |
                   chan_avg4(a, b, c, d, 0) |
                   chan_avg4(a, b, c, d, 8) |
                   chan_avg4(a, b, c, d, 16);
        }
    }
}

static void bilinear(const uint32_t* src, int sw, int sh,
                     uint32_t* dst, int dw, int dh)
{
    if (dw == sw && dh == sh) {
        memcpy(dst, src, (size_t)sw * sh * 4);
        return;
    }
    // Step through y * sh / dh and x * sw / dw as quotient + remainder: no
    // division per pixel for the position, and no overflow however long and
    // thin the image is.
    int fy = 0, yrem = 0;
    for (int y = 0; y < dh; y++) {
        const bool lasty = fy + 1 >= sh;
        const int wy = lasty ? 0 : yrem * 256 / dh; // row weight 0..255
        const uint32_t* r0 = src + (size_t)(lasty ? sh - 1 : fy) * sw;
        const uint32_t* r1 = lasty ? r0 : r0 + sw;
        fy += sh / dh;
        yrem += sh % dh;
        if (yrem >= dh) {
            yrem -= dh;
            fy++;
        }
        uint32_t* o = dst + (size_t)y * dw;
        int nextx = 0, xrem = 0;
        const int step = sw / dw, srem = sw % dw;
        for (int x = 0; x < dw; x++) {
            int fx = nextx;
            int wx = xrem * 256 / dw;
            nextx += step;
            xrem += srem;
            if (xrem >= dw) {
                xrem -= dw;
                nextx++;
            }
            if (fx + 1 >= sw) { fx = sw - 1; wx = 0; }
            uint32_t p00 = r0[fx], p01 = (fx + 1 < sw) ? r0[fx + 1] : p00;
            uint32_t p10 = r1[fx], p11 = (fx + 1 < sw) ? r1[fx + 1] : p10;
            // Per-channel lerp with integer weights: horizontal first,
            // then vertical. Max intermediate is 255*256*256, so the
            // final >>16 lands back in 8 bits without overflow.
            uint32_t px = 0xFF000000u;
            for (int sh = 0; sh < 24; sh += 8) {
                unsigned a = (p00 >> sh) & 0xFF, b = (p01 >> sh) & 0xFF;
                unsigned c = (p10 >> sh) & 0xFF, d = (p11 >> sh) & 0xFF;
                unsigned t = a * (256 - wx) + b * wx;
                unsigned u = c * (256 - wx) + d * wx;
                unsigned v = t * (256 - wy) + u * wy;
                px |= ((v >> 16) & 0xFF) << sh;
            }
            o[x] = px;
        }
    }
}

void img_scale_down(const uint32_t* src, int sw, int sh,
                    uint32_t* dst, int dw, int dh)
{
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0)
        return;

    if (dw == sw && dh == sh) {
        memcpy(dst, src, (size_t)sw * sh * 4);
        return;
    }

    const uint32_t* cur = src;
    int cw = sw, ch = sh;

    // Box-halve while the source is still at least 2x the target in both
    // dimensions: cheap, aliasing-free, and leaves the bilinear pass only
    // a small correction to make.
    while (cw >= dw * 2 && ch >= dh * 2) {
        int nw = cw / 2, nh = ch / 2;
        uint32_t* next = (uint32_t*)malloc((size_t)nw * nh * 4);
        if (!next)
            break;
        box_half(cur, cw, ch, next, nw, nh);
        if (cur != src)
            free((void*)cur);
        cur = next;
        cw = nw;
        ch = nh;
    }

    bilinear(cur, cw, ch, dst, dw, dh);

    if (cur != src)
        free((void*)cur);
}

uint32_t* img_decode_file_letterbox(const char* path, int maxw, int maxh,
                                    uint32_t bg, int* iw, int* ih,
                                    char* err, int errsz)
{
    uint32_t* img = nullptr;
    int w = 0, h = 0;
    if (!img_decode_file(path, &img, &w, &h, err, errsz))
        return nullptr;

    int dw = 0, dh = 0;
    img_fit_dims(w, h, maxw, maxh, &dw, &dh);

    uint32_t* canvas = (uint32_t*)malloc((size_t)maxw * maxh * 4);
    if (!canvas) {
        free(img);
        if (err) snprintf(err, errsz, "out of memory");
        return nullptr;
    }
    for (size_t i = 0; i < (size_t)maxw * maxh; i++)
        canvas[i] = bg;

    int ox = (maxw - dw) / 2;
    int oy = (maxh - dh) / 2;
    uint32_t* scaled = (uint32_t*)malloc((size_t)dw * dh * 4);
    if (!scaled) { // an empty canvas must not be saved as if it were the image
        free(canvas);
        free(img);
        if (err) snprintf(err, errsz, "out of memory");
        return nullptr;
    }
    img_scale_down(img, w, h, scaled, dw, dh);
    for (int y = 0; y < dh; y++)
        memcpy(canvas + (size_t)(oy + y) * maxw + ox,
               scaled + (size_t)y * dw, (size_t)dw * 4);
    free(scaled);

    free(img);
    if (iw) *iw = dw;
    if (ih) *ih = dh;
    return canvas;
}