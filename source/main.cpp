// main.cpp - BooruOunce entry point, state and input state machine.
//
// Port of the 3DS main.c. The app is a straight loop: poll input, route it
// through the modal stack (album notice -> save prompt -> about -> history
// -> keyboard -> main screen), pump the async transfers, draw one frame.
// There is no Screen enum like the 3DS version had: the single 1280x720
// layout always shows the grid, and an empty result set is just "press X
// to search".

#include <cstdlib>
#include <cstring>
#include <cstdio>

#include <switch.h>

#include "app.hpp"
#include "net.hpp"
#include "posts.hpp"
#include "thumbs.hpp"
#include "bigview.hpp"
#include "save.hpp"
#include "music.hpp"
#include "sdata.hpp"
#include "ui.hpp"
#include "keyboard.hpp"
#include "platform.hpp"

/* ------------------------------------------------------------------ */
/* state                                                               */
/* ------------------------------------------------------------------ */

int cursor = 0;
char current_tags[128] = "";

char g_status[256] = "";

/* API providers: safebooru (gelbooru dapi) and konachan.net. The table
   (names + hosts) lives in net.cpp so every URL builder resolves relative
   paths against the site that is actually selected. */
int g_provider = 0;
bool g_save_prompt = false;
bool g_about_open = false;
bool g_searching = false;
bool g_hist_open = false;
int g_hist_sel = 0;
bool g_album_notice = false;
bool g_kbd_open = false;

static bool g_quit = false;

/* ------------------------------------------------------------------ */
/* actions                                                             */
/* ------------------------------------------------------------------ */

static dl_t* s_search_dl = nullptr;

static void do_search(void)
{
    if (g_searching)
        return;
    char enc[512];
    char url[1024];

    g_searching = true;

    /* free sockets so the search request has a clean connection */
    thumbs_suspend();
    bigview_abort();

    snprintf(g_status, sizeof(g_status), "searching...");

    url_encode(current_tags, enc, sizeof(enc));
    if (g_provider == 0)
        snprintf(url, sizeof(url),
                 "https://safebooru.org/index.php?page=dapi&s=post&q=index"
                 "&json=1&limit=%d&tags=%s", MAX_POSTS, enc);
    else
        snprintf(url, sizeof(url),
                 "https://konachan.net/post.json?limit=%d&tags=%s",
                 MAX_POSTS, enc);

    s_search_dl = dl_start(url, true);
    if (!s_search_dl) {
        g_searching = false;
        post_count = 0;
        cursor = 0;
        snprintf(g_status, sizeof(g_status), "search failed");
    }
}

/* Tag input: the system software keyboard (swkbd applet) is the primary on
   Switch 2 - real IME, gamepad navigation, paste. swkbdCreate initializes the
   configuration; swkbdShow blocks until the user decides and closes the
   applet holder itself; swkbdClose releases the configuration resources. Any
   non-zero result falls back to the built-in on-screen keyboard. */
static void open_keyboard(void)
{
    SwkbdConfig kbd;
    Result rc = swkbdCreate(&kbd, 0);
    if (R_FAILED(rc)) {
        g_kbd_open = true;
        return;
    }

    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetHeaderText(&kbd, "BooruOunce search");
    swkbdConfigSetGuideText(&kbd, "tag1 tag2 ...");
    swkbdConfigSetInitialText(&kbd, current_tags);
    swkbdConfigSetStringLenMax(&kbd, 127);
    swkbdConfigSetOkButtonText(&kbd, "Search");

    /* The limit is in UTF-16 code units; UTF-8 can use three bytes per unit. */
    char out[3 * 127 + 4] = {0};
    rc = swkbdShow(&kbd, out, sizeof(out));
    swkbdClose(&kbd);
    if (rc == 0) {
        snprintf(current_tags, sizeof(current_tags), "%s", out);
        do_search();
    } else {
        g_kbd_open = true;
    }
}

static void go_home(void)
{
    current_tags[0] = 0;
    do_search(); /* front page = the "home images" */
}

/* Pump the in-flight search. Runs every frame; on completion the result
   replaces the post list and every cache is reset around it. */
static void search_pump(void)
{
    if (!s_search_dl)
        return;

    int r = dl_pump(s_search_dl);
    if (r == DL_MORE)
        return;

    if (r == DL_TIMEOUT) {
        /* The stall watchdog handed the dl to the reaper; the worker still
           owns it, so drop the pointer without reading anything. */
        s_search_dl = nullptr;
        post_count = 0;
        cursor = 0;
        snprintf(g_status, sizeof(g_status), "search timed out");
        g_searching = false;
        return;
    }

    long code = dl_code(s_search_dl);
    uint32_t sz = dl_size(s_search_dl);
    char err[128];
    snprintf(err, sizeof(err), "%s", dl_err(s_search_dl));
    const uint8_t* buf = dl_buf(s_search_dl);

    /* dl_abort frees the download buffer. Copy the response while it is still
       alive; parse_posts needs a NUL-terminated C string. */
    char* json = nullptr;
    if (r == DL_DONE && code == 200 && sz > 0) {
        json = (char*)malloc(sz + 1);
        if (json) {
            memcpy(json, buf, sz);
            json[sz] = 0;
        }
    }
    dl_abort(s_search_dl);
    s_search_dl = nullptr;

    if (r != DL_DONE || code != 200 || sz == 0) {
        post_count = 0;
        cursor = 0;
        if (r == DL_ERR && err[0])
            snprintf(g_status, sizeof(g_status), "search failed: %s", err);
        else if (code != 200)
            snprintf(g_status, sizeof(g_status), "search failed: http %ld",
                     code);
        else
            snprintf(g_status, sizeof(g_status), "search failed: empty");
        g_searching = false;
        return;
    }
    if (!json) {
        g_searching = false;
        snprintf(g_status, sizeof(g_status), "out of memory");
        return;
    }
    parse_posts(json);
    free(json);

    cursor = 0;
    thumbs_reset();
    bigview_reset();
    save_reset();
    bigview_request(cursor);
    sdata_hist_push(current_tags);
    g_searching = false;

    if (post_count == 0)
        snprintf(g_status, sizeof(g_status), "no results");
    else
        g_status[0] = 0;
}

/* ------------------------------------------------------------------ */
/* cursor movement                                                     */
/* ------------------------------------------------------------------ */

static void move_cursor(int delta)
{
    if (post_count <= 0)
        return;

    int c = cursor + delta;
    if (c < 0)
        c = 0;
    if (c > post_count - 1)
        c = post_count - 1;
    if (c != cursor) {
        /* Move immediately. Waiting for all twelve thumbnails of the page
           we are leaving made paging feel broken, and it bought nothing:
           the LRU cache already keeps them, so coming back is instant,
           and thumbs that are still in flight simply keep filling in. */
        cursor = c;
        bigview_request(cursor);
    }
}

/* The stick reports every frame, so it needs its own repeat throttle;
   the D-pad is already edge-triggered via buttons_down() and throttling
   it would swallow legitimate presses. */
#define STICK_THRESH      12000 /* raw HID range is +-32767 */
#define STICK_THROTTLE_MS 80

static uint32_t s_last_move = 0;

static void stick_move(void)
{
    int dx = 0, dy = 0;
    platform_stick(&dx, &dy);
    bool horiz = (dx > STICK_THRESH || dx < -STICK_THRESH);
    bool vert = (dy > STICK_THRESH || dy < -STICK_THRESH);
    if (!horiz && !vert)
        return;

    uint32_t now = platform_now_ms();
    if (now - s_last_move < STICK_THROTTLE_MS)
        return;
    s_last_move = now;

    /* dominant axis wins; horizontal breaks ties */
    if (horiz && (!vert || (dx > 0 ? dx : -dx) >= (dy > 0 ? dy : -dy)))
        move_cursor(dx > 0 ? 1 : -1);
    else
        move_cursor(dy > 0 ? GRID_COLS : -GRID_COLS);
}

/* ------------------------------------------------------------------ */
/* input                                                               */
/* ------------------------------------------------------------------ */

/* touch debounce: ignore taps faster than 100ms (prevents mass-touch OOM) */
static uint32_t s_last_touch = 0;

static void handle_touch(int px, int py)
{
    uint32_t now = platform_now_ms();
    if (now - s_last_touch < 100)
        return;
    s_last_touch = now;

    /* the keyboard owns the screen while it is open */
    if (g_kbd_open) {
        int r = keyboard_touch(px, py);
        if (r == 2) {
            g_kbd_open = false;
            do_search();
        } else if (r == 0) {
            g_kbd_open = false; /* tapped off the panel: dismiss */
        }
        return;
    }

    int post = -1, row = -1;
    UiAction a = ui_touch(px, py, &post, &row);
    switch (a) {
    case UI_HOME:
        go_home();
        break;
    case UI_SEARCHBAR:
        open_keyboard();
        break;
    case UI_SITE:
        g_provider = (g_provider + 1) % PV_COUNT;
        sdata_set_provider(g_provider);
        current_tags[0] = 0;
        post_count = 0;
        cursor = 0;
        thumbs_reset();
        bigview_reset();
        save_reset();
        snprintf(g_status, sizeof(g_status), "site: %s", provider_name());
        break;
    case UI_HIST:
        if (sdata_hist_count() > 0) {
            g_hist_sel = 0;
            g_hist_open = true;
        }
        break;
    case UI_ABOUT:
        g_about_open = true;
        break;
    case UI_SOUND:
        music_toggle();
        break;
    case UI_CELL:
        if (post >= 0 && post < post_count && post != cursor) {
            cursor = post;
            bigview_request(cursor);
        }
        break;
    case UI_BIGVIEW:
        if (post_count > 0)
            g_save_prompt = true;
        break;
    case UI_SAVE_SD:
        g_save_prompt = false;
        save_request(cursor, SAVE_DEST_SD);
        break;
    case UI_SAVE_AVATAR:
        g_save_prompt = false;
        save_request(cursor, SAVE_DEST_AVATAR);
        break;
    case UI_SAVE_ALBUM:
        g_save_prompt = false;
        save_request(cursor, SAVE_DEST_ALBUM);
        break;
    case UI_SAVE_CANCEL:
        g_save_prompt = false;
        break;
    case UI_HIST_ROW: {
        const char* h = sdata_hist_get(row);
        if (h) {
            strncpy(current_tags, h, sizeof(current_tags) - 1);
            current_tags[sizeof(current_tags) - 1] = 0;
            g_hist_open = false;
            do_search();
        }
        break;
    }
    case UI_CLOSE:
        if (g_album_notice)
            g_album_notice = false;
        else if (g_about_open)
            g_about_open = false;
        else if (g_hist_open)
            g_hist_open = false;
        break;
    default:
        break;
    }
}

static void handle_buttons(uint64_t down)
{
    /* PLUS quits from anywhere, like the 3DS START did from the main
       screen - but modals must not be able to trap the user in */
    if (down & HidNpadButton_Plus) {
        g_quit = true;
        return;
    }
    if (down & HidNpadButton_ZL) {
        music_toggle();
        return;
    }

    if (g_album_notice) {
        /* first album-save notice: anything dismisses it */
        if (down & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_X |
                    HidNpadButton_Y | HidNpadButton_Minus))
            g_album_notice = false;
        return;
    }

    if (g_save_prompt) {
        /* save-destination dialog */
        if (down & HidNpadButton_A) {
            g_save_prompt = false;
            save_request(cursor, SAVE_DEST_SD);
        } else if (down & HidNpadButton_Y) {
            g_save_prompt = false;
            save_request(cursor, SAVE_DEST_AVATAR);
        } else if (down & HidNpadButton_X) {
            g_save_prompt = false;
            save_request(cursor, SAVE_DEST_ALBUM);
        } else if (down & HidNpadButton_B) {
            g_save_prompt = false;
        }
        return;
    }

    if (g_about_open) {
        /* about popup: any button dismisses it */
        if (down & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_X |
                    HidNpadButton_Y | HidNpadButton_Minus))
            g_about_open = false;
        return;
    }

    if (g_hist_open) {
        /* search-history overlay */
        int n = sdata_hist_count();
        if (n > 0) {
            if ((down & HidNpadButton_Up) && g_hist_sel > 0)
                g_hist_sel--;
            if ((down & HidNpadButton_Down) && g_hist_sel < n - 1)
                g_hist_sel++;
            if (down & HidNpadButton_A) {
                const char* h = sdata_hist_get(g_hist_sel);
                if (h) {
                    strncpy(current_tags, h, sizeof(current_tags) - 1);
                    current_tags[sizeof(current_tags) - 1] = 0;
                    g_hist_open = false;
                    do_search();
                }
            }
        }
        if (down & HidNpadButton_B)
            g_hist_open = false;
        return;
    }

    if (g_kbd_open) {
        /* A confirms the tags, B cancels - the same contract the touch
           keyboard implements */
        if (down & HidNpadButton_A) {
            g_kbd_open = false;
            do_search();
        } else if (down & HidNpadButton_B) {
            g_kbd_open = false;
        }
        return;
    }

    if (down & HidNpadButton_A && post_count > 0)
        g_save_prompt = true;

    if (down & HidNpadButton_X)
        open_keyboard();

    /* like the other modals, history stays shut during a search: picking
       an entry while one is in flight is a silent no-op */
    if ((down & HidNpadButton_Y) && !g_searching && sdata_hist_count() > 0) {
        g_hist_sel = 0;
        g_hist_open = true;
    }

    if (down & HidNpadButton_B)
        go_home();

    if (down & HidNpadButton_Minus) {
        g_provider = (g_provider + 1) % PV_COUNT;
        sdata_set_provider(g_provider);
        current_tags[0] = 0;
        post_count = 0;
        cursor = 0;
        thumbs_reset();
        bigview_reset();
        save_reset();
        snprintf(g_status, sizeof(g_status), "site: %s", provider_name());
    }

    if (down & HidNpadButton_Up)
        move_cursor(-GRID_COLS);
    if (down & HidNpadButton_Down)
        move_cursor(GRID_COLS);
    if (down & HidNpadButton_Left)
        move_cursor(-1);
    if (down & HidNpadButton_Right)
        move_cursor(1);
    if (down & HidNpadButton_L)
        move_cursor(-PAGE_SIZE);
    if (down & HidNpadButton_R)
        move_cursor(PAGE_SIZE);

    stick_move();
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

/* every init step is individually optional, so teardown has to be safe to
   run from a partially-built state */
static void teardown(void)
{
    if (s_search_dl) {
        dl_abort(s_search_dl);
        s_search_dl = nullptr;
    }
    thumbs_exit();
    bigview_exit();
    save_exit();
    music_exit();
    sdata_exit();
    net_exit(); /* after every dl_t has been aborted */
    platform_exit();
}

int main(void)
{
    if (!platform_init())
        return 1;

    /* SD card for settings, saves and the album temp file. Failure just
       means those features degrade; the browser still runs. */
    fsdevMountSdmc();

    sdata_load();
    g_provider = sdata_provider();
    if (g_provider < 0 || g_provider >= PV_COUNT)
        g_provider = 0;

    net_init();
    thumbs_init();
    bigview_init();
    save_init();
    /* Audio is optional: a missing RomFS asset or audren failure must not
       prevent the browser from starting. */
    music_init();

    /* front page on launch: the 3DS had a title screen for this, but on
       one screen an empty grid is indistinguishable from a broken app,
       and the first successful load is also the proof that TLS works */
    do_search();

    while (appletMainLoop()) {
        uint32_t frame_t0 = platform_now_ms();

        platform_poll_input();

        uint64_t down = platform_buttons_down();
        if (down)
            handle_buttons(down);

        int tx = 0, ty = 0;
        if (platform_touch_down(&tx, &ty))
            handle_touch(tx, ty);

        /* async pumps: search first so a finished result is visible the
           same frame, then the per-frame housekeeping */
        search_pump();
        net_pump();
        thumbs_update(cursor);
        bigview_pump();
        save_pump();
        music_pump();

        if (save_take_album_notice() && !sdata_album_warn()) {
            sdata_set_album_warn();
            g_album_notice = true;
        }

        sdata_pump(); /* flush settings off the input/critical path */

        uint32_t stride = 0;
        if (platform_begin(&stride)) {
            ui_draw();
            platform_end();
        }

        /* pace to ~60fps; the remaining work of a frame is the sleep */
        uint32_t elapsed = platform_now_ms() - frame_t0;
        if (elapsed < 16)
            svcSleepThread((uint64_t)(16 - elapsed) * 1000 * 1000);

        if (g_quit)
            break;
    }

    teardown();
    return 0;
}