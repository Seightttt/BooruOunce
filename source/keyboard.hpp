// keyboard.hpp - on-screen QWERTY overlay for tag entry.
//
// The 3DS version used the system swkbd; homebrew on Switch 2 has no
// equivalent, so the keyboard is drawn and touched in-app. Touches are
// routed here before the rest of the UI; A confirms / B cancels from
// the caller.

#pragma once

#include <cstdint>

// Draws the keyboard panel (call while the keyboard is open).
void keyboard_draw(void);

// Routes a touch. Returns:
//   0 - the touch was not consumed (outside the panel)
//   1 - the tag text was edited (a key was pressed)
//   2 - GO was pressed (the caller should run the search)
int keyboard_touch(int px, int py);