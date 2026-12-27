// music.hpp - the original Booru3DS background music.
//
// The OGG is embedded in the NRO's RomFS and decoded once at startup. The
// resulting PCM is handed to audren as a looping buffer, so playback does not
// depend on a network transfer or on the 3DS ndsp API.

#pragma once

#include <stdbool.h>

bool music_init(void);
void music_exit(void);
void music_pump(void); /* call every frame */

void music_set_on(bool on);
void music_toggle(void);
bool music_on(void);
bool music_available(void);
