// bigview.hpp - the single large-image slot beside the thumbnail grid.
//
// One transfer at a time, coalescing rapid cursor moves onto the
// in-flight request instead of aborting it. Failures retry after a few
// seconds rather than sticking, the same way thumbnails do.

#pragma once

#include <cstdint>

void bigview_init(void);
void bigview_exit(void);
void bigview_reset(void);
void bigview_abort(void);
void bigview_request(int post);

// Returns the decoded RGBA8 pixels for post (NULL unless ready) and its
// dimensions. Valid until the next bigview_request()/reset()/pump().
bool bigview_get(int post, const uint32_t** px, int* w, int* h);

// The same for an enlarged copy of the post's thumbnail, to show until
// bigview_get() has the real image. False if the thumbnail is not loaded.
bool bigview_preview(int post, const uint32_t** px, int* w, int* h);

bool bigview_busy(void);
bool bigview_failed(void);
uint32_t bigview_bytes(void); /* bytes buffered so far, for the status line */
void bigview_pump(void);       /* call every frame */

const char* bigview_error(void);
