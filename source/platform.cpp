// platform.cpp - Switch 2 window, framebuffer, input, time and 2D drawing.

#include <cstdlib>
#include <cstring>

#include "platform.hpp"
#include "font8x16.hpp"
#include "image.hpp"

// hid reports touches in 1280x720 units whatever the panel resolution, the
// same units as the layout, so the mapping is 1:1; if a future firmware
// reports something else, these are the only knobs.
#define TOUCH_MAP_X 1
#define TOUCH_MAP_Y 1

namespace {

NWindow*   s_win = nullptr;
Framebuffer s_fb;
bool       s_fb_ok = false;
int        s_fb_w = SCREEN_W; // framebuffer size in pixels
int        s_fb_h = SCREEN_H;
uint32_t*  s_fb_data = nullptr;
uint32_t   s_stride = 0;

PadState            s_pad;
HidTouchScreenState s_touch;
bool                s_touch_prev = false;

} // namespace

//--- lifecycle ----------------------------------------------------------------

bool platform_init(void)
{
    s_win = nwindowGetDefault();
    if (!s_win)
        return false;

    // The panel is 1920x1080. A 1280x720 framebuffer would be stretched over
    // it, which blurs every image; it is only the fallback.
    static const int sizes[][2] = { { 1920, 1080 }, { SCREEN_W, SCREEN_H } };
    for (const auto& size : sizes) {
        if (R_FAILED(framebufferCreate(&s_fb, s_win, size[0], size[1],
                                       PIXEL_FORMAT_RGBA_8888, 2)))
            continue;
        if (R_FAILED(framebufferMakeLinear(&s_fb))) {
            framebufferClose(&s_fb);
            continue;
        }
        s_fb_w = size[0];
        s_fb_h = size[1];
        s_fb_ok = true;
        break;
    }
    if (!s_fb_ok)
        return false;

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&s_pad);
    memset(&s_touch, 0, sizeof(s_touch));
    hidInitializeTouchScreen();

    platform_calibrate();

    return true;
}

void platform_exit(void)
{
    if (s_fb_ok) {
        framebufferClose(&s_fb);
        s_fb_ok = false;
    }
}

//--- per-frame ----------------------------------------------------------------

uint32_t* platform_begin(uint32_t* stride)
{
    s_fb_data = (uint32_t*)framebufferBegin(&s_fb, stride);
    /* framebufferBegin reports the stride in BYTES; the drawing code
       indexes a uint32_t* buffer, so store it in pixels. Using the byte
       value here walks four rows ahead per screen row and runs off the
       end of the framebuffer (crashed the first full-screen fill). */
    s_stride = *stride >> 2;
    return s_fb_data;
}

void platform_end(void)
{
    if (s_fb_data) {
        framebufferEnd(&s_fb);
        s_fb_data = nullptr;
    }
}

//--- input ---------------------------------------------------------------------

void platform_poll_input(void)
{
    padUpdate(&s_pad);
    memset(&s_touch, 0, sizeof(s_touch));
    hidGetTouchScreenStates(&s_touch, 1);
}

uint64_t platform_buttons_down(void)
{
    return padGetButtonsDown(&s_pad);
}

uint64_t platform_buttons_hold(void)
{
    /* libounce has no "hold" accessor; padGetButtons is the held state */
    return padGetButtons(&s_pad);
}

void platform_stick(int* dx, int* dy)
{
    HidAnalogStickState st = padGetStickPos(&s_pad, 0);
    *dx = st.x;
    *dy = st.y;
}

bool platform_touch_down(int* x, int* y)
{
    bool now = s_touch.count > 0;
    bool edge = now && !s_touch_prev;
    s_touch_prev = now;
    if (edge) {
        *x = (int)(s_touch.touches[0].x * TOUCH_MAP_X);
        *y = (int)(s_touch.touches[0].y * TOUCH_MAP_Y);
        return true;
    }
    return false;
}

bool platform_touch_held(int* x, int* y)
{
    if (s_touch.count <= 0)
        return false;
    *x = (int)(s_touch.touches[0].x * TOUCH_MAP_X);
    *y = (int)(s_touch.touches[0].y * TOUCH_MAP_Y);
    return true;
}

//--- time ---------------------------------------------------------------------

namespace {
// System tick rate, calibrated once at init against svcSleepThread. The
// header does not document the frequency and it is not worth guessing:
// every consumer compares differences against timeouts in ms, so a wrong
// scale would silently stretch or compress every retry window.
uint32_t s_ticks_per_ms = 25000; // sane fallback, replaced by calibration
}

void platform_calibrate(void)
{
    uint64_t t0 = svcGetSystemTick();
    svcSleepThread(10 * 1000 * 1000); // 10 ms
    uint64_t dt = svcGetSystemTick() - t0;
    if (dt >= 10)
        s_ticks_per_ms = (uint32_t)(dt / 10);
    if (s_ticks_per_ms == 0)
        s_ticks_per_ms = 1;
}

uint32_t platform_now_ms(void)
{
    return (uint32_t)(svcGetSystemTick() / s_ticks_per_ms);
}

//--- drawing ------------------------------------------------------------------

int platform_px(int layout)
{
    // floor, also for negatives, so neighbouring rects always meet
    int v = layout * s_fb_h;
    return v >= 0 ? v / SCREEN_H : -((-v + SCREEN_H - 1) / SCREEN_H);
}

namespace {

// Fill in framebuffer pixels, [x0,x1) x [y0,y1), clipped.
void fill_px(int x0, int y0, int x1, int y1, uint32_t color)
{
    if (!s_fb_data)
        return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s_fb_w) x1 = s_fb_w;
    if (y1 > s_fb_h) y1 = s_fb_h;
    if (x0 >= x1 || y0 >= y1)
        return;
    uint32_t* first = s_fb_data + (size_t)y0 * s_stride + x0;
    for (int i = 0; i < x1 - x0; i++)
        first[i] = color;
    for (int y = y0 + 1; y < y1; y++)
        memcpy(first + (size_t)(y - y0) * s_stride, first,
               (size_t)(x1 - x0) * 4);
}

// color over dst, a/128 opaque
inline uint32_t blend(uint32_t dst, uint32_t color, unsigned a)
{
    uint32_t out = 0xFF000000u;
    for (int sh = 0; sh < 24; sh += 8) {
        unsigned d = (dst >> sh) & 0xFF, c = (color >> sh) & 0xFF;
        out |= ((d * (128 - a) + c * a) >> 7) << sh;
    }
    return out;
}

// One 8x16 glyph drawn cw x ch pixels large. At 1080p a font pixel is 1.5
// screen pixels wide, so each screen pixel is weighted by how much of it the
// glyph covers; rounding instead would make the strokes uneven.
void draw_glyph(int gx, int gy, const uint8_t* bits, int cw, int ch,
                uint32_t color)
{
    if (gx < 0 || gy < 0 || gx + cw > s_fb_w || gy + ch > s_fb_h)
        return;
    for (int dy = 0; dy < ch; dy++) {
        uint32_t* dst = s_fb_data + (size_t)(gy + dy) * s_stride + gx;
        int y0 = dy * FONT_GLYPH_H, y1 = y0 + FONT_GLYPH_H;
        for (int dx = 0; dx < cw; dx++) {
            int x0 = dx * FONT_GLYPH_W, x1 = x0 + FONT_GLYPH_W;
            unsigned area = 0; // out of GLYPH_W * GLYPH_H == 128
            for (int r = y0 / ch; r * ch < y1; r++) {
                if (!bits[r])
                    continue;
                int oy = (y1 < (r + 1) * ch ? y1 : (r + 1) * ch) -
                         (y0 > r * ch ? y0 : r * ch);
                for (int c = x0 / cw; c * cw < x1; c++)
                    if (bits[r] & (1 << (FONT_GLYPH_W - 1 - c)))
                        area += oy *
                                ((x1 < (c + 1) * cw ? x1 : (c + 1) * cw) -
                                 (x0 > c * cw ? x0 : c * cw));
            }
            if (area >= 128)
                dst[dx] = color;
            else if (area)
                dst[dx] = blend(dst[dx], color, area);
        }
    }
}

} // namespace

void draw_fill_rect(int x, int y, int w, int h, uint32_t color)
{
    fill_px(platform_px(x), platform_px(y), platform_px(x + w),
            platform_px(y + h), color);
}

void draw_rect_outline(int x, int y, int w, int h, int t, uint32_t color)
{
    // one pixel thickness for all four sides, whatever they round to
    int x0 = platform_px(x), x1 = platform_px(x + w);
    int y0 = platform_px(y), y1 = platform_px(y + h);
    int pt = platform_px(t);
    fill_px(x0, y0, x1, y0 + pt, color);
    fill_px(x0, y1 - pt, x1, y1, color);
    fill_px(x0, y0, x0 + pt, y1, color);
    fill_px(x1 - pt, y0, x1, y1, color);
}

int text_width(const char* s, int scale)
{
    int cols = 0;
    for (; *s; s++)
        if (*s != '\n')
            cols++;
    return cols * FONT_GLYPH_W * scale;
}

void draw_text(int x, int y, const char* s, uint32_t color, int scale)
{
    if (!s_fb_data)
        return;
    const int cw = platform_px(FONT_GLYPH_W * scale);
    const int ch = platform_px(FONT_GLYPH_H * scale);
    const int left = platform_px(x);
    int gx = left, gy = platform_px(y);
    for (const char* p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '\n') {
            gx = left;
            gy += ch;
            continue;
        }
        int idx = c - FONT_FIRST_CHAR;
        if (idx < 0 || idx >= FONT_NUM_CHARS)
            idx = '?' - FONT_FIRST_CHAR;
        draw_glyph(gx, gy, &font8x16[idx][0], cw, ch, color);
        gx += cw;
    }
}

void draw_text_right(int right_x, int y, const char* s, uint32_t color, int scale)
{
    draw_text(right_x - text_width(s, scale), y, s, color, scale);
}

void draw_text_center(int center_x, int y, const char* s, uint32_t color, int scale)
{
    draw_text(center_x - text_width(s, scale) / 2, y, s, color, scale);
}

void draw_image_fit(int x, int y, int box_w, int box_h,
                    const uint32_t* src, int sw, int sh)
{
    if (!s_fb_data || !src || sw <= 0 || sh <= 0)
        return;
    const int bw = platform_px(box_w), bh = platform_px(box_h);
    int dw = 0, dh = 0;
    img_fit_dims(sw, sh, bw, bh, &dw, &dh);
    const int x0 = platform_px(x) + (bw - dw) / 2;
    const int y0 = platform_px(y) + (bh - dh) / 2;
    if (x0 < 0 || y0 < 0 || x0 + dw > s_fb_w || y0 + dh > s_fb_h)
        return; // every box in the layout is on screen

    int prev = -1;
    for (int dy = 0; dy < dh; dy++) {
        uint32_t* dst = s_fb_data + (size_t)(y0 + dy) * s_stride + x0;
        int sy = (int)((int64_t)dy * sh / dh);
        const uint32_t* row = src + (size_t)sy * sw;
        if (dw == sw) {
            memcpy(dst, row, (size_t)dw * 4);
        } else if (sy == prev) {
            memcpy(dst, dst - s_stride, (size_t)dw * 4);
        } else {
            // step through dx * sw / dw without a division per pixel
            const int step = sw / dw, srem = sw % dw;
            for (int dx = 0, sx = 0, rem = 0; dx < dw; dx++) {
                dst[dx] = row[sx];
                sx += step;
                rem += srem;
                if (rem >= dw) {
                    rem -= dw;
                    sx++;
                }
            }
        }
        prev = sy;
    }
}
