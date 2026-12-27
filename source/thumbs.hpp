// thumbs.hpp - async thumbnail cache.
//
// A couple of network transfers at a time, decoded and downscaled on the
// main thread; call thumbs_update(cursor) every frame. Slots own their
// decoded RGBA buffers, so thumb_get() hands the UI a stable pointer
// until the slot is evicted.

#pragma once

#include <cstdint>

/* async thumbnail cache: a couple of network transfers at a time,
   decoded on the main thread; call thumbs_update(cursor) every frame */
void thumbs_init(void);
void thumbs_exit(void);
void thumbs_reset(void);
void thumbs_suspend(void); /* abort in-flight transfers, keep ready thumbs */
void thumbs_update(int cursor);

// Returns the decoded RGBA8 pixels for post (NULL if not ready yet) and
// its dimensions. The pointer stays valid until the slot is evicted by
// thumbs_update(), so draw immediately after fetching.
bool thumb_get(int post, const uint32_t** px, int* w, int* h);