// platform.cpp - Switch 2 window, framebuffer, input, time and 2D drawing.

#include <cstdlib>
#include <cstring>

#include "platform.hpp"
#include "font8x16.hpp"

// The touchscreen reports coordinates in the panel's native space. The
// Switch 2 panel is 1280x720 like the framebuffer, so the mapping is 1:1;
// if a future firmware reports something else, these are the only knobs.
#define TOUCH_MAP_X 1
#define TOUCH_MAP_Y 1

namespace {

NWindow*   s_win = nullptr;
Framebuffer s_fb;
bool       s_fb_ok = false;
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

    Result rc = framebufferCreate(&s_fb, s_win, SCREEN_W, SCREEN_H,
                                  PIXEL_FORMAT_RGBA_8888, 2);
    if (R_FAILED(rc))
        return false;
    framebufferMakeLinear(&s_fb);
    s_fb_ok = true;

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

namespace {

inline void fb_plot(int x, int y, uint32_t color)
{
    if (!s_fb_data || x < 0 || y < 0 || x >= SCREEN_W || y >= SCREEN_H)
        return;
    s_fb_data[(size_t)y * s_stride + x] = color;
}

} // namespace

void draw_fill_rect(int x, int y, int w, int h, uint32_t color)
{
    if (!s_fb_data)
        return;
    // clip
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > SCREEN_W) w = SCREEN_W - x;
    if (y + h > SCREEN_H) h = SCREEN_H - y;
    if (w <= 0 || h <= 0)
        return;
    for (int row = 0; row < h; row++) {
        uint32_t* dst = s_fb_data + (size_t)(y + row) * s_stride + x;
        for (int col = 0; col < w; col++)
            dst[col] = color;
    }
}

void draw_rect_outline(int x, int y, int w, int h, int t, uint32_t color)
{
    draw_fill_rect(x, y, w, t, color);
    draw_fill_rect(x, y + h - t, w, t, color);
    draw_fill_rect(x, y, t, h, color);
    draw_fill_rect(x + w - t, y, t, h, color);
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
    int cx = x;
    for (const char* p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '\n') {
            cx = x;
            y += FONT_GLYPH_H * scale;
            continue;
        }
        int idx = c - FONT_FIRST_CHAR;
        const uint8_t* glyph = (idx >= 0 && idx < FONT_NUM_CHARS)
            ? &font8x16[idx][0]
            : &font8x16['?' - FONT_FIRST_CHAR][0];
        for (int row = 0; row < FONT_GLYPH_H; row++) {
            uint8_t bits = glyph[row];
            if (!bits)
                continue;
            for (int col = 0; col < FONT_GLYPH_W; col++) {
                if (!(bits & (1 << (FONT_GLYPH_W - 1 - col))))
                    continue;
                if (scale == 1)
                    fb_plot(cx + col, y + row, color);
                else
                    draw_fill_rect(cx + col * scale, y + row * scale,
                                   scale, scale, color);
            }
        }
        cx += FONT_GLYPH_W * scale;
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

void draw_image(int x, int y, const uint32_t* src, int sw, int sh,
                int dw, int dh)
{
    if (!s_fb_data || !src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
        return;
    for (int dy = 0; dy < dh; dy++) {
        int ty = y + dy;
        if (ty < 0 || ty >= SCREEN_H)
            continue;
        int sy = dy * sh / dh;
        const uint32_t* srcrow = src + (size_t)sy * sw;
        for (int dx = 0; dx < dw; dx++) {
            int tx = x + dx;
            if (tx < 0 || tx >= SCREEN_W)
                continue;
            int sx = dx * sw / dw;
            fb_plot(tx, ty, srcrow[sx]);
        }
    }
}

void draw_image_fit(int x, int y, int box_w, int box_h,
                    const uint32_t* src, int sw, int sh)
{
    if (sw <= 0 || sh <= 0)
        return;
    int dw = box_w, dh = (int)((int64_t)box_w * sh / sw);
    if (dh > box_h) {
        dh = box_h;
        dw = (int)((int64_t)box_h * sw / sh);
    }
    draw_image(x + (box_w - dw) / 2, y + (box_h - dh) / 2, src, sw, sh, dw, dh);
}
