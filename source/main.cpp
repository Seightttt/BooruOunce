// main.cpp - BooruOunce entry point, state and input state machine.
//
// Port of the 3DS main.c. The app is a straight loop: poll input, route it
// through the modal stack (album notice -> 18+ warning -> save prompt ->
// about -> history -> keyboard -> main screen), pump the async transfers, draw one frame.
// The single 1280x720 layout has two states: the original title/home screen
// before the first search, and the consolidated image/grid browser afterwards.

#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <climits>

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
Screen screen = SCR_HOME;

char g_status[256] = "";

/* API providers. The table (names, hosts, API types) lives in net.cpp so
   every URL builder resolves relative paths against the site that is actually selected. */
int g_provider = 0;
bool g_save_prompt = false;
bool g_about_open = false;
bool g_adult_prompt = false;
bool g_searching = false;
bool g_end_of_results = false;
bool g_hist_open = false;
int g_hist_sel = 0;
bool g_album_notice = false;
bool g_kbd_open = false;

static bool g_quit = false;
static bool s_romfs_ready = false;

/* ------------------------------------------------------------------ */
/* actions                                                             */
/* ------------------------------------------------------------------ */

static dl_t* s_search_dl = nullptr;
static int s_next_batch = 0;       /* zero-based batch to request next */
static int s_pending_cursor = -1;  /* movement waiting for an appended batch */
static bool s_append = false;      /* current response extends the old list */
static bool s_append_unmet = false; /* last append has not succeeded (yet) */
static uint32_t s_append_ms = 0;    /* when that append was requested */
static int s_empty_batches = 0;     /* filtered to nothing, in a row */

/* Give up on a query after this many batches without a post to show. */
#define MAX_EMPTY_BATCHES 5

/* Cancellation is safe here: dl_abort leaves the allocation to the reaper,
   and the pointer is never used again. Starting a new query or changing the
   provider therefore cannot let an old response populate the new state. */
static void cancel_search(void)
{
    if (s_search_dl) {
        dl_abort(s_search_dl);
        s_search_dl = nullptr;
    }
    g_searching = false;
}

static void start_request(bool append)
{
    char enc[512];
    char url[NET_URL_CAP];

    s_append = append;
    s_append_unmet = append;
    s_append_ms = platform_now_ms();
    g_searching = true;
    snprintf(g_status, sizeof(g_status), "%s",
             append ? "loading more..." : "searching...");

    /* sent as typed; no tags at all lists the newest posts */
    url_encode(current_tags, enc, sizeof(enc));

    if (s_next_batch < 0 || s_next_batch > INT_MAX / POST_BATCH_SIZE) {
        g_searching = false;
        snprintf(g_status, sizeof(g_status), "too many results");
        return;
    }
    const Provider* pv = provider();
    switch (pv->api) {
    case API_GELBOORU:
        /* pid is a 0-based page number, so pid=1 starts at post 100. (Only
           the website's own page links use it as a post offset.) */
        snprintf(url, sizeof(url),
                 "https://%s/index.php?page=dapi&s=post&q=index"
                 "&json=1&limit=%d&pid=%d&tags=%s",
                 pv->host, POST_BATCH_SIZE, s_next_batch, enc);
        break;
    case API_MOEBOORU:
    case API_DANBOORU:
        /* page is 1-based */
        snprintf(url, sizeof(url), "https://%s/%s?limit=%d&page=%d&tags=%s",
                 pv->host,
                 pv->api == API_DANBOORU ? "posts.json" : "post.json",
                 POST_BATCH_SIZE, s_next_batch + 1, enc);
        break;
    }

    s_search_dl = dl_start(url, true);
    if (!s_search_dl) {
        g_searching = false;
        snprintf(g_status, sizeof(g_status), "%s",
                 append ? "could not load more" : "search failed");
    }
}

/* A new query always starts with batch zero and replaces the old result set. */
static void do_search(void)
{
    cancel_search();
    posts_clear();
    cursor = 0;
    s_next_batch = 0;
    s_pending_cursor = -1;
    g_end_of_results = false;
    screen = SCR_LIST;

    thumbs_reset();
    bigview_reset();
    save_reset();
    s_empty_batches = 0;
    if (!provider()->adult && sfw_query_blocked(current_tags)) {
        g_end_of_results = true;
        snprintf(g_status, sizeof(g_status), "that tag is blocked");
        return;
    }
    start_request(false);
}

/* Moving past the loaded end requests one more 100-post batch. Existing
   posts, thumbnails and the current big view stay alive while it loads. */
static void load_next_batch(void)
{
    if (g_searching || g_end_of_results || post_count <= 0)
        return;
    start_request(true);
}

/* Load the next batch while the last few screens of this one are browsed, so
   paging does not stop at every 100th post. A failed attempt is not repeated
   for a while; moving past the end still retries at once. */
#define PREFETCH_POSTS    (3 * PAGE_SIZE)
#define PREFETCH_RETRY_MS 10000

static void prefetch_pump(void)
{
    if (screen != SCR_LIST || cursor < post_count - PREFETCH_POSTS)
        return;
    if (s_append_unmet && platform_now_ms() - s_append_ms < PREFETCH_RETRY_MS)
        return;
    load_next_batch();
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
    /* Home is a real pre-search screen, not an implicit front-page query.
       Cancel old work and drop result indices before clearing the list so no
       late response or image transfer can refer to a different result set. */
    cancel_search();
    current_tags[0] = 0;
    posts_clear();
    cursor = 0;
    s_next_batch = 0;
    s_pending_cursor = -1;
    g_end_of_results = false;
    screen = SCR_HOME;
    thumbs_reset();
    bigview_reset();
    g_status[0] = 0;
}

static void set_provider(int pv)
{
    cancel_search();
    g_provider = pv;
    sdata_set_provider(g_provider);
    current_tags[0] = 0;
    posts_clear();
    cursor = 0;
    s_next_batch = 0;
    s_pending_cursor = -1;
    g_end_of_results = false;
    screen = SCR_HOME;
    thumbs_reset();
    bigview_reset();
    save_reset();
    snprintf(g_status, sizeof(g_status), "site: %s", provider_name());
}

/* On to the next site, passing over the adult ones unless they are on. */
static void switch_provider(void)
{
    int pv = g_provider;
    do
        pv = (pv + 1) % PV_COUNT;
    while (g_providers[pv].adult && !sdata_adult());
    set_provider(pv);
}

/* The 18+ setting, on the home screen. Turning it on always goes through the
   warning; turning it off is immediate and leaves an adult site. */
static void toggle_adult(void)
{
    if (!sdata_adult()) {
        g_adult_prompt = true;
        return;
    }
    sdata_set_adult(false);
    if (provider()->adult)
        set_provider(0);
    snprintf(g_status, sizeof(g_status), "18+ sites are off");
}

static void answer_adult_prompt(bool yes)
{
    g_adult_prompt = false;
    if (!yes)
        return;
    sdata_set_adult(true);
    snprintf(g_status, sizeof(g_status),
             "18+ sites are on: press MINUS or tap the site name to change site");
}

/* Pump the in-flight search. A new query replaces the list; an appended
   batch leaves all existing posts and caches untouched. */
static void search_pump(void)
{
    if (!s_search_dl)
        return;

    int r = dl_pump(s_search_dl);
    if (r == DL_MORE)
        return;

    const bool append = s_append;
    if (r == DL_TIMEOUT) {
        /* The stall watchdog handed the dl to the reaper; do not touch it. */
        s_search_dl = nullptr;
        g_searching = false;
        snprintf(g_status, sizeof(g_status), "%s",
                 append ? "could not load more: timed out" : "search timed out");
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
        g_searching = false;
        if (code == 422 && provider()->api == API_DANBOORU)
            snprintf(g_status, sizeof(g_status), "this site allows 2 tags");
        else if (r == DL_ERR && err[0])
            snprintf(g_status, sizeof(g_status), "%s: %s",
                     append ? "could not load more" : "search failed", err);
        else if (code != 200)
            snprintf(g_status, sizeof(g_status), "%s: http %ld",
                     append ? "could not load more" : "search failed", code);
        else
            snprintf(g_status, sizeof(g_status), "%s",
                     append ? "could not load more: empty" : "search failed: empty");
        return;
    }
    if (!json) {
        g_searching = false;
        snprintf(g_status, sizeof(g_status), "out of memory");
        return;
    }

    int received = 0;
    int added = parse_posts(json, &received, !provider()->adult);
    free(json);
    g_searching = false;
    if (added < 0) {
        /* parse_posts is transactional: a failed append leaves the old list. */
        snprintf(g_status, sizeof(g_status), "out of memory");
        return;
    }

    s_append_unmet = false;
    s_next_batch++;
    g_end_of_results = received < POST_BATCH_SIZE;

    /* A whole batch can be filtered out. Go on to the next one, but not
       through the site's entire archive. */
    if (added > 0) {
        s_empty_batches = 0;
    } else if (!g_end_of_results) {
        if (++s_empty_batches < MAX_EMPTY_BATCHES) {
            start_request(append);
            return;
        }
        g_end_of_results = true;
    }

    if (append) {
        if (s_pending_cursor >= 0) {
            if (s_pending_cursor < post_count)
                cursor = s_pending_cursor;
            else if (post_count > 0)
                cursor = post_count - 1; /* a short final batch */
            s_pending_cursor = -1;
            if (post_count > 0)
                bigview_request(cursor);
        }
        if (added == 0)
            snprintf(g_status, sizeof(g_status), "end of results");
        else
            g_status[0] = 0;
        return;
    }

    cursor = 0;
    screen = SCR_LIST;
    thumbs_reset();
    bigview_reset();
    save_reset();
    sdata_hist_push(current_tags);
    if (post_count > 0) {
        bigview_request(cursor);
        g_status[0] = 0;
    } else {
        snprintf(g_status, sizeof(g_status), "no results");
    }
}

/* ------------------------------------------------------------------ */
/* cursor movement                                                     */
/* ------------------------------------------------------------------ */

static void move_cursor(int delta)
{
    if (post_count <= 0)
        return;

    int c = cursor + delta;
    if (c >= post_count && delta > 0 && !g_end_of_results) {
        /* Remember the exact requested position. If this is the final short
           batch, clamp to its last post when the response arrives. */
        s_pending_cursor = c;
        load_next_batch();
        return;
    }

    if (c < 0)
        c = 0;
    if (c > post_count - 1)
        c = post_count - 1;
    if (c != cursor) {
        s_pending_cursor = -1; /* manual movement cancels a pending jump */
        cursor = c;
        bigview_request(cursor);
    }
}

/* The prompt saves whatever the cursor is on, so a jump still waiting for
   the next batch must not move the cursor underneath it. */
static void open_save_prompt(void)
{
    s_pending_cursor = -1;
    g_save_prompt = true;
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
        switch_provider();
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
    case UI_ADULT:
        toggle_adult();
        break;
    case UI_ADULT_YES:
        answer_adult_prompt(true);
        break;
    case UI_ADULT_NO:
        answer_adult_prompt(false);
        break;
    case UI_CELL:
        /* A direct selection also cancels a jump waiting for the next batch. */
        s_pending_cursor = -1;
        if (post >= 0 && post < post_count && post != cursor) {
            cursor = post;
            bigview_request(cursor);
        }
        break;
    case UI_BIGVIEW:
        if (post_count > 0)
            open_save_prompt();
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

    if (g_adult_prompt) {
        if (down & HidNpadButton_B)
            answer_adult_prompt(false);
        else if (down & HidNpadButton_A)
            answer_adult_prompt(true);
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

    if (screen == SCR_LIST && (down & HidNpadButton_A) && post_count > 0)
        open_save_prompt();

    if (screen == SCR_HOME && (down & HidNpadButton_ZR)) {
        toggle_adult();
        return;
    }

    /* nothing to save on the home screen, so A searches there like X */
    if ((down & HidNpadButton_X) ||
        (screen == SCR_HOME && (down & HidNpadButton_A)))
        open_keyboard();

    /* history stays shut during a search, but not while more results of the
       current one load in the background */
    if ((down & HidNpadButton_Y) && (!g_searching || s_append) &&
        sdata_hist_count() > 0) {
        g_hist_sel = 0;
        g_hist_open = true;
    }

    if (screen == SCR_LIST && (down & HidNpadButton_B))
        go_home();

    if (down & HidNpadButton_Minus)
        switch_provider();

    if (screen == SCR_LIST) {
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
    ui_exit();
    if (s_romfs_ready) {
        romfsExit();
        s_romfs_ready = false;
    }
    posts_exit();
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
    /* ROMFS is shared by the bundled music and home artwork. Keep one mount
       for both so an audio failure cannot make the title artwork disappear. */
    s_romfs_ready = R_SUCCEEDED(romfsInit());
    /* Audio is optional: a missing OGG asset or audren failure must not
       prevent the browser or the home artwork from starting. */
    music_init();
    ui_init();

    /* Stay on the original title screen until the user explicitly searches
       or switches providers. No network request is made at startup. */
    screen = SCR_HOME;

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
        prefetch_pump();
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