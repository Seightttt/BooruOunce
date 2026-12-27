// ui.cpp - software-rendered single-screen UI.
//
// Port of the 3DS ui.c, consolidated onto one screen: the 3DS split
// browsing (bottom) from viewing (top); here the big view and the
// thumbnail grid sit side by side. The 3DS drew with citro2d sprites and
// the system swkbd; everything here is rect blits of the 8x16 font plus
// the in-app keyboard (keyboard.cpp), because homebrew on Switch has no
// 2D accelerator worth the setup and no system keyboard.

#include "ui.hpp"

#include <cstdio>
#include <cstring>

#include "app.hpp"
#include "net.hpp"
#include "posts.hpp"
#include "thumbs.hpp"
#include "bigview.hpp"
#include "save.hpp"
#include "music.hpp"
#include "sdata.hpp"
#include "keyboard.hpp"
#include "platform.hpp"

//--- overlay geometry (shared by draw + touch, kept as macros so both
//    sides see the exact same numbers) ---------------------------------------

#define SP_W 640
#define SP_H 300
#define SP_X ((SCREEN_W - SP_W) / 2)
#define SP_Y ((SCREEN_H - SP_H) / 2)
#define SP_SD_X    (SP_X + 30)
#define SP_AV_X    (SP_X + 230)
#define SP_AL_X    (SP_X + 430)
#define SP_BTN_Y   (SP_Y + 90)
#define SP_BTN_W   180
#define SP_BTN_H   90
#define SP_CA_X    (SP_X + 190)
#define SP_CA_Y    (SP_Y + 210)
#define SP_CA_W    260
#define SP_CA_H    60

#define HS_W 720
#define HS_H 560
#define HS_X ((SCREEN_W - HS_W) / 2)
#define HS_Y ((SCREEN_H - HS_H) / 2)
#define HS_ROW_H   48
#define HS_ROW_Y0  (HS_Y + 70)

#define AB_W 800
#define AB_H 440
#define AB_X ((SCREEN_W - AB_W) / 2)
#define AB_Y ((SCREEN_H - AB_H) / 2)

#define AN_W 720
#define AN_H 280
#define AN_X ((SCREEN_W - AN_W) / 2)
#define AN_Y ((SCREEN_H - AN_H) / 2)

//--- icons (rect approximations; the software renderer has no triangles) ----

static void icon_home(int cx, int cy)
{
    // roof: three stacked bars, then the body with a door cut out
    draw_fill_rect(cx - 4, cy - 12, 8, 3, COL_TEXT);
    draw_fill_rect(cx - 8, cy - 9, 16, 3, COL_TEXT);
    draw_fill_rect(cx - 12, cy - 6, 24, 3, COL_TEXT);
    draw_fill_rect(cx - 9, cy - 3, 18, 13, COL_TEXT);
    draw_fill_rect(cx - 3, cy + 2, 6, 8, COL_BTN);
}

static void icon_hist(int cx, int cy)
{
    // ring clock: thick ring + two hands
    draw_rect_outline(cx - 10, cy - 10, 20, 20, 3, COL_TEXT);
    draw_fill_rect(cx - 1, cy - 7, 3, 8, COL_TEXT);  // minute hand
    draw_fill_rect(cx - 1, cy - 1, 7, 3, COL_TEXT);  // hour hand
}

static void icon_about(int cx, int cy)
{
    // document with a folded corner and text lines
    draw_fill_rect(cx - 9, cy - 11, 18, 22, COL_TEXT);
    draw_fill_rect(cx + 3, cy - 11, 6, 6, COL_BTN);
    draw_fill_rect(cx - 5, cy - 3, 10, 2, COL_BTN);
    draw_fill_rect(cx - 5, cy + 1, 10, 2, COL_BTN);
    draw_fill_rect(cx - 5, cy + 5, 10, 2, COL_BTN);
}

//--- helpers ------------------------------------------------------------------

static void scrim(void)
{
    draw_fill_rect(0, 0, SCREEN_W, SCREEN_H, COL(20, 22, 26));
}

static void panel(int x, int y, int w, int h)
{
    draw_fill_rect(x, y, w, h, COL_CARD);
    draw_rect_outline(x, y, w, h, 2, COL_LINE);
}

// vertical centre for scale-16*s text inside a box
static int ty(int box_y, int box_h, int s)
{
    return box_y + (box_h - 16 * s) / 2;
}

//--- top bar ------------------------------------------------------------------

static void draw_topbar(void)
{
    draw_fill_rect(0, 0, SCREEN_W, TOPBAR_H, COL_BAR);
    draw_fill_rect(0, TOPBAR_H - 2, SCREEN_W, 2, COL_LINE);

    // home
    draw_fill_rect(HOME_BTN_X, HOME_BTN_Y, HOME_BTN_S, HOME_BTN_S, COL_BTN);
    draw_rect_outline(HOME_BTN_X, HOME_BTN_Y, HOME_BTN_S, HOME_BTN_S, 2,
                      COL_LINE);
    icon_home(HOME_BTN_X + HOME_BTN_S / 2, HOME_BTN_Y + HOME_BTN_S / 2);

    // search bar: the tags being searched, or a hint when empty
    draw_fill_rect(SBAR_X, SBAR_Y, SBAR_W, SBAR_H, COL_BG);
    draw_rect_outline(SBAR_X, SBAR_Y, SBAR_W, SBAR_H, 2, COL_LINE);
    if (current_tags[0])
        draw_text(SBAR_X + 12, ty(SBAR_Y, SBAR_H, 1), current_tags, COL_TEXT,
                  1);
    else
        draw_text(SBAR_X + 12, ty(SBAR_Y, SBAR_H, 1), "search...", COL_DIM, 1);

    // site button
    draw_fill_rect(SITE_X, SITE_Y, SITE_W, SITE_H, COL_BTN);
    draw_rect_outline(SITE_X, SITE_Y, SITE_W, SITE_H, 2, COL_LINE);
    draw_text_center(SITE_X + SITE_W / 2, ty(SITE_Y, SITE_H, 1),
                     provider_name(), COL_TEXT, 1);

    // history + about
    draw_fill_rect(HIST_X, HIST_Y, HIST_S, HIST_S, COL_BTN);
    draw_rect_outline(HIST_X, HIST_Y, HIST_S, HIST_S, 2, COL_LINE);
    icon_hist(HIST_X + HIST_S / 2, HIST_Y + HIST_S / 2);

    draw_fill_rect(ABOUT_X, ABOUT_Y, ABOUT_S, ABOUT_S, COL_BTN);
    draw_rect_outline(ABOUT_X, ABOUT_Y, ABOUT_S, ABOUT_S, 2, COL_LINE);
    icon_about(ABOUT_X + ABOUT_S / 2, ABOUT_Y + ABOUT_S / 2);

    // status line, right-aligned; long errors are cut at the button edge
    if (g_status[0]) {
        char st[64];
        snprintf(st, sizeof(st), "%.28s", g_status);
        draw_text_right(SCREEN_W - 10, ty(0, TOPBAR_H, 1), st, COL_DIM, 1);
    }
}

//--- big view ------------------------------------------------------------------

static void draw_bigview(void)
{
    draw_fill_rect(BIG_X, BIG_Y, BIG_W, BIG_H, COL_VIEW);
    draw_rect_outline(BIG_X, BIG_Y, BIG_W, BIG_H, 2, COL_LINE);

    const uint32_t* px = nullptr;
    int w = 0, h = 0;
    if (post_count > 0 && cursor >= 0 && cursor < post_count &&
        bigview_get(cursor, &px, &w, &h)) {
        draw_image_fit(BIG_X, BIG_Y, BIG_W, BIG_H, px, w, h);
        return;
    }

    const char* msg = nullptr;
    uint32_t col = COL_DIM;
    char tmp[192];
    if (g_searching)
        msg = "searching...";
    else if (post_count <= 0)
        msg = "press X to search";
    else if (bigview_busy()) {
        snprintf(tmp, sizeof(tmp), "loading image... %u KB",
                 bigview_bytes() / 1024);
        msg = tmp;
    } else if (bigview_failed() && bigview_error()[0]) {
        msg = bigview_error();
        col = COL_ERR;
    }
    if (msg)
        draw_text_center(BIG_X + BIG_W / 2, BIG_Y + BIG_H / 2 - 16, msg, col,
                         2);
}

//--- thumbnail grid ---------------------------------------------------------------

static void draw_grid(void)
{
    int first = (cursor / PAGE_SIZE) * PAGE_SIZE;
    for (int i = 0; i < PAGE_SIZE; i++) {
        int post = first + i;
        if (post >= post_count)
            break;
        int col = i % GRID_COLS, row = i / GRID_COLS;
        int x = GRID_X + col * CELL_W;
        int y = GRID_Y + row * CELL_H;
        int w = CELL_W - 2, h = CELL_H - 2;
        bool sel = (post == cursor);

        draw_fill_rect(x, y, w, h, sel ? COL_SEL_FILL : COL_CARD);
        draw_rect_outline(x, y, w, h, sel ? 2 : 1, sel ? COL_ACCENT : COL_LINE);

        const uint32_t* px = nullptr;
        int iw = 0, ih = 0;
        if (thumb_get(post, &px, &iw, &ih)) {
            draw_image(x + (w - iw) / 2, y + (h - ih) / 2, px, iw, ih, iw,
                       ih);
        } else {
            draw_text_center(x + w / 2, y + h / 2 - 8, "...", COL_DIM, 1);
        }
    }
}

//--- bottom bar ---------------------------------------------------------------------

static void draw_botbar(void)
{
    draw_fill_rect(0, BOTBAR_Y, SCREEN_W, BOTBAR_H, COL_BAR);
    draw_fill_rect(0, BOTBAR_Y, SCREEN_W, 2, COL_LINE);

    char left[64];
    if (post_count > 0) {
        int pages = (post_count + PAGE_SIZE - 1) / PAGE_SIZE;
        snprintf(left, sizeof(left), "page %d/%d   post %d/%d",
                 cursor / PAGE_SIZE + 1, pages, cursor + 1, post_count);
    } else {
        snprintf(left, sizeof(left), "no posts");
    }
    draw_text(10, ty(BOTBAR_Y, BOTBAR_H, 1), left, COL_TEXT, 1);

    draw_text_right(SND_X - 10, ty(BOTBAR_Y, BOTBAR_H, 1),
                    "A save  X search  Y hist  B home  - site  + quit",
                    COL_DIM, 1);

    const bool sound_ready = music_available();
    const char* sound_label = !sound_ready ? "SND N/A"
                                           : (music_on() ? "SND ON" : "SND OFF");
    draw_fill_rect(SND_X, SND_Y, SND_W, SND_H,
                   sound_ready && music_on() ? COL_SEL_FILL : COL_BTN);
    draw_rect_outline(SND_X, SND_Y, SND_W, SND_H, 2, COL_LINE);
    draw_text_center(SND_X + SND_W / 2, ty(SND_Y, SND_H, 1), sound_label,
                     sound_ready && music_on() ? COL_TEXT : COL_DIM, 1);
}

//--- overlays ------------------------------------------------------------------------

static void draw_save_prompt(void)
{
    scrim();
    panel(SP_X, SP_Y, SP_W, SP_H);

    char title[64];
    snprintf(title, sizeof(title), "save post %d",
             (post_count > 0 ? cursor + 1 : 0));
    draw_text_center(SP_X + SP_W / 2, SP_Y + 28, title, COL_TEXT, 2);

    draw_fill_rect(SP_SD_X, SP_BTN_Y, SP_BTN_W, SP_BTN_H, COL_BTN);
    draw_rect_outline(SP_SD_X, SP_BTN_Y, SP_BTN_W, SP_BTN_H, 2, COL_LINE);
    draw_text_center(SP_SD_X + SP_BTN_W / 2, SP_BTN_Y + 22, "SD CARD",
                     COL_TEXT, 2);
    draw_text_center(SP_SD_X + SP_BTN_W / 2, SP_BTN_Y + 56,
                     "original file", COL_DIM, 1);

    draw_fill_rect(SP_AV_X, SP_BTN_Y, SP_BTN_W, SP_BTN_H, COL_BTN);
    draw_rect_outline(SP_AV_X, SP_BTN_Y, SP_BTN_W, SP_BTN_H, 2, COL_LINE);
    draw_text_center(SP_AV_X + SP_BTN_W / 2, SP_BTN_Y + 22, "AVATAR",
                     COL_TEXT, 2);
    draw_text_center(SP_AV_X + SP_BTN_W / 2, SP_BTN_Y + 56,
                     "avatars/booruounce", COL_DIM, 1);

    draw_fill_rect(SP_AL_X, SP_BTN_Y, SP_BTN_W, SP_BTN_H, COL_BTN);
    draw_rect_outline(SP_AL_X, SP_BTN_Y, SP_BTN_W, SP_BTN_H, 2, COL_LINE);
    draw_text_center(SP_AL_X + SP_BTN_W / 2, SP_BTN_Y + 22, "ALBUM",
                     COL_TEXT, 2);
    draw_text_center(SP_AL_X + SP_BTN_W / 2, SP_BTN_Y + 56,
                     "to the album", COL_DIM, 1);

    draw_fill_rect(SP_CA_X, SP_CA_Y, SP_CA_W, SP_CA_H, COL_BTN);
    draw_rect_outline(SP_CA_X, SP_CA_Y, SP_CA_W, SP_CA_H, 2, COL_LINE);
    draw_text_center(SP_CA_X + SP_CA_W / 2, ty(SP_CA_Y, SP_CA_H, 1), "CANCEL",
                     COL_TEXT, 1);

    draw_text_center(SP_X + SP_W / 2, SP_Y + SP_H - 24,
                     "A: SD   Y: avatar   X: album   B: cancel", COL_DIM, 1);
}

static void draw_hist(void)
{
    scrim();
    panel(HS_X, HS_Y, HS_W, HS_H);

    draw_text_center(HS_X + HS_W / 2, HS_Y + 24, "search history", COL_TEXT,
                     2);

    int n = sdata_hist_count();
    if (n <= 0) {
        draw_text_center(HS_X + HS_W / 2, HS_Y + HS_H / 2, "no history yet",
                         COL_DIM, 2);
    } else {
        for (int i = 0; i < n; i++) {
            int ry = HS_ROW_Y0 + i * HS_ROW_H;
            bool sel = (i == g_hist_sel);
            if (sel)
                draw_fill_rect(HS_X + 20, ry, HS_W - 40, HS_ROW_H - 6,
                               COL_SEL_FILL);
            char row[80];
            const char* h = sdata_hist_get(i);
            snprintf(row, sizeof(row), "%.60s", h ? h : "");
            draw_text(HS_X + 34, ry + (HS_ROW_H - 6 - 16) / 2, row,
                      sel ? COL_TEXT : COL_DIM, 1);
        }
    }

    draw_text_center(HS_X + HS_W / 2, HS_Y + HS_H - 26,
                     "tap a row to search   B: close", COL_DIM, 1);
}

static void draw_about(void)
{
    scrim();
    panel(AB_X, AB_Y, AB_W, AB_H);

    draw_text_center(AB_X + AB_W / 2, AB_Y + 36, "BooruOunce", COL_TEXT, 3);
    draw_text_center(AB_X + AB_W / 2, AB_Y + 90,
                     "a booru browser for Nintendo Switch 2", COL_DIM, 1);

    int y = AB_Y + 150;
    const char* lines[] = {
        "port of Booru3DS by Misakii-P (MIT license)",
        "sites: safebooru.org / konachan.net",
        "SFW content only",
        "",
        "saves: SD, avatar folder or system album",
        "music: original Booru3DS loop (ZL toggles)",
    };
    for (int i = 0; i < 6; i++) {
        draw_text_center(AB_X + AB_W / 2, y, lines[i], COL_TEXT, 1);
        y += 30;
    }

    draw_text_center(AB_X + AB_W / 2, AB_Y + AB_H - 30, "tap or B: close",
                     COL_DIM, 1);
}

static void draw_album_notice(void)
{
    scrim();
    panel(AN_X, AN_Y, AN_W, AN_H);

    draw_text_center(AN_X + AN_W / 2, AN_Y + 40, "saved to the album!",
                     COL_OK, 2);
    draw_text_center(AN_X + AN_W / 2, AN_Y + 110,
                     "the image was added to the system album,",
                     COL_TEXT, 1);
    draw_text_center(AN_X + AN_W / 2, AN_Y + 140,
                     "with its source URL attached.", COL_TEXT, 1);

    draw_text_center(AN_X + AN_W / 2, AN_Y + AN_H - 30, "tap or B: close",
                     COL_DIM, 1);
}

//--- public ------------------------------------------------------------------------

void ui_draw(void)
{
    draw_fill_rect(0, 0, SCREEN_W, SCREEN_H, COL_BG);

    draw_topbar();
    draw_bigview();
    draw_grid();
    draw_botbar();

    // modal overlays, most modal last
    if (g_save_prompt)
        draw_save_prompt();
    if (g_about_open)
        draw_about();
    if (g_hist_open)
        draw_hist();
    if (g_album_notice)
        draw_album_notice();
    if (g_kbd_open)
        keyboard_draw();
}

UiAction ui_touch(int px, int py, int* post, int* hist_row)
{
    if (post)
        *post = -1;
    if (hist_row)
        *hist_row = -1;

    if (g_album_notice)
        return UI_CLOSE;

    if (g_save_prompt) {
        if (in_rect(px, py, SP_SD_X, SP_BTN_Y, SP_BTN_W, SP_BTN_H))
            return UI_SAVE_SD;
        if (in_rect(px, py, SP_AV_X, SP_BTN_Y, SP_BTN_W, SP_BTN_H))
            return UI_SAVE_AVATAR;
        if (in_rect(px, py, SP_AL_X, SP_BTN_Y, SP_BTN_W, SP_BTN_H))
            return UI_SAVE_ALBUM;
        // cancel button, or anywhere off the buttons: the dialog closes
        return UI_SAVE_CANCEL;
    }

    if (g_about_open)
        return UI_CLOSE;

    if (g_hist_open) {
        if (!in_rect(px, py, HS_X, HS_Y, HS_W, HS_H))
            return UI_CLOSE;
        int n = sdata_hist_count();
        int row = (py - HS_ROW_Y0) / HS_ROW_H;
        if (row >= 0 && row < n &&
            py < HS_ROW_Y0 + row * HS_ROW_H + HS_ROW_H - 6) {
            if (hist_row)
                *hist_row = row;
            return UI_HIST_ROW;
        }
        return UI_NONE;
    }

    // main screen
    if (in_rect(px, py, HOME_BTN_X, HOME_BTN_Y, HOME_BTN_S, HOME_BTN_S))
        return UI_HOME;
    if (in_rect(px, py, SBAR_X, SBAR_Y, SBAR_W, SBAR_H))
        return UI_SEARCHBAR;
    if (in_rect(px, py, SITE_X, SITE_Y, SITE_W, SITE_H))
        return UI_SITE;
    if (in_rect(px, py, HIST_X, HIST_Y, HIST_S, HIST_S))
        return UI_HIST;
    if (in_rect(px, py, ABOUT_X, ABOUT_Y, ABOUT_S, ABOUT_S))
        return UI_ABOUT;
    if (in_rect(px, py, SND_X, SND_Y, SND_W, SND_H))
        return UI_SOUND;

    if (px >= GRID_X && py >= GRID_Y) {
        int col = (px - GRID_X) / CELL_W;
        int row = (py - GRID_Y) / CELL_H;
        if (col < GRID_COLS && row < GRID_ROWS) {
            int first = (cursor / PAGE_SIZE) * PAGE_SIZE;
            int i = first + row * GRID_COLS + col;
            if (i < post_count) {
                if (post)
                    *post = i;
                return UI_CELL;
            }
        }
    }

    if (in_rect(px, py, BIG_X, BIG_Y, BIG_W, BIG_H))
        return UI_BIGVIEW;

    return UI_NONE;
}