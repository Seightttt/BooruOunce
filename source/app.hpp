// app.hpp - shared state and layout constants for BooruOunce.
//
// The 3DS original split browsing (bottom screen) from viewing (top screen).
// The Switch 2 has one 1280x720 screen, so the layout is consolidated:
//
//   +--------------------------------------------------------------+
//   | [HOME] [ search bar............... ] [site] [H] [?]  status  |  top bar
//   +--------------------------------+-----------------------------+
//   |                                |  [ ][ ][ ]                  |
//   |          big image             |  [ ][ ][ ]                  |
//   |         (fit, letterbox)       |  [ ][ ][ ]   thumbnail grid |
//   |                                |  [ ][ ][ ]                  |
//   +--------------------------------+-----------------------------+
//   | page 1/N  post 3/N        hints: A save  X search  Y hist    |  bottom bar
//   +--------------------------------------------------------------+
//
// Everything is drawn in software into a linear RGBA8 framebuffer
// (platform.hpp); pixel format is little-endian 0xAABBGGRR in a u32.
// The constants below are 1280x720 layout units, which are also what the
// touchscreen reports. The framebuffer itself is 1920x1080.

#pragma once

#include <cstdint>

//--- screen -------------------------------------------------------------------

typedef enum { SCR_HOME, SCR_LIST } Screen;

constexpr int SCREEN_W = 1280;
constexpr int SCREEN_H = 720;

// Pre-search title layout, based on assets/sc1.png. The original 400x240
// artwork is drawn at 2x; the lower half carries the app/provider labels,
// a large touch search button and Switch 2 control hints.
constexpr int HOME_ART_X = 240;
constexpr int HOME_ART_Y = 0;
constexpr int HOME_ART_W = 800;
constexpr int HOME_ART_H = 480;
constexpr int HOME_TITLE_Y = 492;
constexpr int HOME_SITE_X = 490;
constexpr int HOME_SITE_Y = 544;
constexpr int HOME_SITE_W = 300;
constexpr int HOME_SITE_H = 36;
constexpr int HOME_SEARCH_X = 340;
constexpr int HOME_SEARCH_Y = 588;
constexpr int HOME_SEARCH_W = 600;
constexpr int HOME_SEARCH_H = 56;
constexpr int HOME_HIST_X = 40;
constexpr int HOME_HIST_Y = 620;
constexpr int HOME_HIST_S = 64;
constexpr int HOME_ABOUT_X = 1176;
constexpr int HOME_ABOUT_Y = 620;
constexpr int HOME_ABOUT_S = 64;
constexpr int HOME_SND_X = 1160;
constexpr int HOME_SND_Y = 16;
constexpr int HOME_SND_W = 90;
constexpr int HOME_SND_H = 28;
constexpr int HOME_ADULT_X = 30;
constexpr int HOME_ADULT_Y = 16;
constexpr int HOME_ADULT_W = 130;
constexpr int HOME_ADULT_H = 28;
constexpr int HOME_FOOTER_Y = 684;

//--- top bar ------------------------------------------------------------------

constexpr int TOPBAR_H    = 56;
constexpr int HOME_BTN_X  = 6;
constexpr int HOME_BTN_Y  = 6;
constexpr int HOME_BTN_S  = 44;

constexpr int SBAR_X      = 58;
constexpr int SBAR_Y      = 8;
constexpr int SBAR_W      = 690;
constexpr int SBAR_H      = 40;

constexpr int SITE_X      = 756;
constexpr int SITE_Y      = 8;
constexpr int SITE_W      = 190;
constexpr int SITE_H      = 40;

constexpr int HIST_X      = 954;
constexpr int HIST_Y      = 8;
constexpr int HIST_S      = 40;

constexpr int ABOUT_X     = 1002;
constexpr int ABOUT_Y     = 8;
constexpr int ABOUT_S     = 40;

//--- main area ----------------------------------------------------------------

constexpr int BIG_X = 8;
constexpr int BIG_Y = 62;
constexpr int BIG_W = 792;
constexpr int BIG_H = 612;

constexpr int GRID_X     = 808;
constexpr int GRID_Y     = 62;
constexpr int CELL_W     = 152;   // cell pitch including the 2px gap
constexpr int CELL_H     = 152;
constexpr int GRID_COLS  = 3;
constexpr int GRID_ROWS  = 4;
constexpr int PAGE_SIZE  = GRID_COLS * GRID_ROWS; // 12, matches the API page

// thumbnail size: the cell interior is 148x148, thumbs are capped just
// below that so the border always shows
constexpr int THUMB_MAX_DIM = 144;

//--- bottom bar ---------------------------------------------------------------

constexpr int BOTBAR_Y = 680;
constexpr int BOTBAR_H = SCREEN_H - BOTBAR_Y; // 40

// Sound control sits at the right end of the bottom bar, leaving the page
// counter and the existing keyboard hints room to their left.
constexpr int SND_X = 1180;
constexpr int SND_Y = BOTBAR_Y + 6;
constexpr int SND_W = 90;
constexpr int SND_H = 28;

//--- theme (light, ported from the 3DS ui.c) ----------------------------------

// RGBA8 packed little-endian: byte order R,G,B,A in memory.
#define COL(r, g, b) ((uint32_t)(0xFF000000u | ((uint32_t)(b) << 16) | \
                                ((uint32_t)(g) << 8)  | (uint32_t)(r)))

constexpr uint32_t COL_BG     = COL(255, 255, 255);
constexpr uint32_t COL_BAR    = COL(233, 236, 241);
constexpr uint32_t COL_CARD   = COL(246, 248, 251);
constexpr uint32_t COL_LINE   = COL(212, 216, 224);
constexpr uint32_t COL_BTN    = COL(228, 232, 238);
constexpr uint32_t COL_ACCENT = COL(64, 150, 220);
constexpr uint32_t COL_SEL    = COL(64, 150, 220); // used with alpha below
constexpr uint32_t COL_TEXT   = COL(36, 38, 44);
constexpr uint32_t COL_DIM    = COL(140, 144, 152);
constexpr uint32_t COL_INK    = COL(22, 22, 26);
constexpr uint32_t COL_VIEW   = COL(24, 26, 30);   // letterbox behind big image
constexpr uint32_t COL_ERR    = COL(200, 60, 50);
constexpr uint32_t COL_OK     = COL(60, 160, 80);

// selection fill: COL_ACCENT at ~24% alpha pre-blended over COL_CARD, so the
// software renderer never needs per-pixel alpha blending
constexpr uint32_t COL_SEL_FILL = COL(203, 224, 244);

//--- shared state (defined in main.cpp) ---------------------------------------

extern int cursor;                 // index of the selected post
extern char current_tags[128];     // tag string being searched / edited
extern Screen screen;              // title/home or results/list
extern char g_status[256];         // one-line status shown in the current screen
extern int g_provider;             // index into the provider table (net.hpp)
extern bool g_searching;           // a search transfer is in flight
extern bool g_end_of_results;      // the last batch was short (or empty)
extern bool g_save_prompt;         // save-destination dialog open
extern bool g_about_open;          // about overlay open
extern bool g_adult_prompt;        // 18+ warning open
extern bool g_hist_open;           // search-history overlay open
extern int g_hist_sel;             // highlighted history row
extern bool g_album_notice;        // first-album-save notice open
extern bool g_kbd_open;            // on-screen keyboard open (tag editing)

//--- small helpers ------------------------------------------------------------

inline bool in_rect(int px, int py, int x, int y, int w, int h)
{
    return px >= x && px < x + w && py >= y && py < y + h;
}
