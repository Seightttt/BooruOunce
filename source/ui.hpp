// ui.hpp - the single 1280x720 layout: drawing and touch routing.
//
// ui_draw() renders everything (top bar, big view, thumbnail grid, bottom
// bar, overlays and the keyboard) into the current framebuffer.
// ui_touch() maps a tap to a UiAction; main.cpp interprets it. The
// geometry constants live in app.hpp so drawing and routing cannot drift.

#pragma once

typedef enum {
    UI_NONE,
    UI_HOME,        // home button: return to the pre-search title screen
    UI_SEARCHBAR,   // search bar tapped: open the keyboard
    UI_SITE,        // site button: cycle provider
    UI_HIST,        // history button
    UI_ABOUT,       // about button
    UI_SOUND,       // bottom-bar sound on/off button
    UI_ADULT,       // home: the 18+ setting
    UI_ADULT_YES,   // 18+ warning: turn it on
    UI_ADULT_NO,    // 18+ warning: leave it off
    UI_CELL,        // thumbnail cell; *post gets the index
    UI_BIGVIEW,     // big view tapped: save prompt
    UI_SAVE_SD,     // save prompt: save the original to SD
    UI_SAVE_AVATAR, // save prompt: save the original to the avatar folder
    UI_SAVE_ALBUM,  // save prompt: save to the system album
    UI_SAVE_CANCEL, // save prompt: cancel
    UI_HIST_ROW,    // history row tapped; *hist_row gets the index
    UI_CLOSE,       // an overlay was dismissed
} UiAction;

void ui_init(void);   /* decode the two optional home artworks once */
void ui_exit(void);
void ui_draw(void);

UiAction ui_touch(int px, int py, int* post, int* hist_row);