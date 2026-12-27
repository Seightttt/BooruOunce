// platform.hpp - Switch 2 window, framebuffer, input, time and 2D drawing.
//
// Everything the app draws goes through the linear RGBA8 framebuffer of the
// default nwindow (the same pattern switch2-test proved on hardware). Input
// is polled once per frame: npad buttons/stick via the pad runtime, plus the
// touchscreen via hidGetTouchScreenStates.

#pragma once

#include <cstdint>
#include <switch.h>

#include "app.hpp"

//--- lifecycle ----------------------------------------------------------------

// Creates the window + framebuffer (1920x1080, or 1280x720 if that fails),
// configures the pad and the touchscreen.
// Returns false if the framebuffer could not be created (nothing can be
// drawn then; the caller should exit).
bool platform_init(void);
void platform_exit(void);

//--- per-frame ----------------------------------------------------------------

// Begins a frame: returns the framebuffer base (NULL if there is none).
// Must be paired with platform_end() before the next frame.
uint32_t* platform_begin(uint32_t* stride);
void platform_end(void);

//--- input (call platform_poll_input() once per frame, before drawing) -------

void platform_poll_input(void);

// Buttons that went down this frame / are held, and the left stick position
// (raw HID range; only the sign matters for cursor repeat).
uint64_t platform_buttons_down(void);
uint64_t platform_buttons_hold(void);
void platform_stick(int* dx, int* dy);

// Touchscreen. platform_touch_down() is true only on the frame a finger
// lands; x/y are in screen pixels (1280x720 space).
bool platform_touch_down(int* x, int* y);
bool platform_touch_held(int* x, int* y);

//--- time ---------------------------------------------------------------------

// Calibrates the system tick rate against svcSleepThread; call once from
// platform_init before any timeout logic runs.
void platform_calibrate(void);

// Milliseconds since boot, wraps at ~50 days. All retry/timeout logic uses
// differences of these, so wrap-around is handled with unsigned subtraction.
uint32_t platform_now_ms(void);

//--- drawing (operate on the framebuffer from the current platform_begin) ----

// All coordinates and sizes below are layout units (1280x720, app.hpp). The
// framebuffer has more pixels than that, so images should be prepared at
// platform_px() of the size they are shown at to use the full resolution.
int platform_px(int layout);

void draw_fill_rect(int x, int y, int w, int h, uint32_t color);
void draw_rect_outline(int x, int y, int w, int h, int t, uint32_t color);

int  text_width(const char* s, int scale);
void draw_text(int x, int y, const char* s, uint32_t color, int scale);
void draw_text_right(int right_x, int y, const char* s, uint32_t color, int scale);
void draw_text_center(int center_x, int y, const char* s, uint32_t color, int scale);

// Fits src inside the box (keeping aspect) and centres it. A source already
// sized with img_fit_dims() for platform_px() of the box is copied 1:1;
// anything else is scaled with nearest-neighbour.
void draw_image_fit(int x, int y, int box_w, int box_h,
                    const uint32_t* src, int sw, int sh);
