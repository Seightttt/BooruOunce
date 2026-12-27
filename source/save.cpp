// save.cpp - the two save targets.
//
// Port of the 3DS save.c. The SD-card target is the same idea as the
// upstream booru-folder target (stream the untouched original, no
// re-encode). The camera target is replaced by the system album: the
// original is staged to a temp file, letterboxed onto a 1280x720 canvas
// and handed to caps:su, which is the only supported way for homebrew
// to put a custom photo into the album. The EXIF splicing from the 3DS
// camera path has no counterpart - the album entry carries the source
// URL in its user data instead.

#include "save.hpp"

#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <cctype>
#include <sys/stat.h>

#include <switch.h>

#include "app.hpp"
#include "net.hpp"
#include "posts.hpp"
#include "image.hpp"
#include "platform.hpp"

#define SAVE_DIR "sdmc:/switch/booruounce"
#define AVATAR_DIR "sdmc:/avatars/booruounce"
#define ALBUM_TMP SAVE_DIR "/.album_tmp"

/* "saved!" / "save failed" are a 3s toast, not a sticky state - a message
   that never goes away is just permanent noise once you have read it. */
#define SAVE_MSG_MS 3000

static struct
{
    SaveState st;
    SaveDest dest;
    dl_t* dl;
    FILE* fp;
    uint32_t bytes; /* total written */
    char path[256]; /* final name; only a complete download gets it */
    char part[264]; /* file being written, "" when there is none */
    char url[NET_URL_CAP]; /* source URL, embedded in the album user data */
} s = { SAVE_IDLE, SAVE_DEST_SD, nullptr, nullptr, 0, "", "", "" };

/* latched on the first successful album save of this session */
static bool s_album_notice = false;

static uint32_t s_done_ms = 0;
static void mark_done(void) { s_done_ms = platform_now_ms(); }

static char s_err[96] = "";
static void set_err(const char* why) { snprintf(s_err, sizeof(s_err), "%s", why); }

const char* save_error(void) { return s_err; }

bool save_status_live(void)
{
    if (s.st != SAVE_OK && s.st != SAVE_ERR)
        return false;
    return (uint32_t)(platform_now_ms() - s_done_ms) < SAVE_MSG_MS;
}

bool save_take_album_notice(void)
{
    bool v = s_album_notice;
    s_album_notice = false;
    return v;
}

void save_init(void)
{
    mkdir("sdmc:/switch", 0777);
    mkdir(SAVE_DIR, 0777);
    mkdir("sdmc:/avatars", 0777);
    mkdir(AVATAR_DIR, 0777);
    capssuInitialize();
}

/* Release the transfer and delete whatever it was still writing. A finished
   save has already been renamed away, so this never touches one. */
static void finish(void)
{
    if (s.fp) {
        fclose(s.fp);
        s.fp = nullptr;
    }
    if (s.dl) {
        dl_abort(s.dl);
        s.dl = nullptr;
    }
    if (s.part[0]) {
        remove(s.part);
        s.part[0] = 0;
    }
}

void save_exit(void)
{
    finish();
    s.st = SAVE_IDLE;
    capssuExit();
}

void save_reset(void)
{
    if (s.st == SAVE_ACTIVE)
        finish();
    s.st = SAVE_IDLE;
}

SaveState save_state(void)
{
    return s.st;
}

uint32_t save_bytes(void)
{
    return s.bytes;
}

/* ------------------------------------------------------------------ */
/* SD-card target: the untouched original, sanitized filename          */
/* ------------------------------------------------------------------ */

/* Extension of the file a URL points at, or "dat" if it has none. */
static void url_ext(const char* url, char* out, int outsz)
{
    const char* end = url + strcspn(url, "?#");
    const char* dot = end;
    while (dot > url && dot[-1] != '.' && dot[-1] != '/')
        dot--;
    int n = (int)(end - dot);
    bool ok = dot > url && dot[-1] == '.' && n > 0 && n < outsz && n <= 5;
    for (int i = 0; ok && i < n; i++)
        ok = isalnum((unsigned char)dot[i]);
    if (ok)
        snprintf(out, outsz, "%.*s", n, dot);
    else
        snprintf(out, outsz, "dat");
}

static void build_sd_path(int post, SaveDest dest, char* out, int outsz)
{
    Post* p = &posts[post];
    const char* img = p->image;
    const char* slash = strrchr(img, '/');
    if (slash)
        img = slash + 1;

    char name[160];
    int o = 0;
    for (; *img && o < (int)sizeof(name) - 1; img++) {
        unsigned char c = *img;
        if (c == '/' || c == '\\' || c < 0x20 || c == '?' || c == '*' ||
            c == ':' || c == '"' || c == '<' || c == '>' || c == '|')
            c = '_';
        name[o++] = (char)c;
    }
    if (o == 0) { /* only the Gelbooru API has an image field */
        char ext[8];
        url_ext(p->file, ext, sizeof(ext));
        o = snprintf(name, sizeof(name), "%s%u.%s", provider()->save_prefix,
                     p->id, ext);
    }
    name[o] = 0;

    const char* dir = dest == SAVE_DEST_AVATAR ? AVATAR_DIR : SAVE_DIR;
    snprintf(out, outsz, "%s/%s", dir, name);
}

static void resolve(const char* cand, char* out, int outsz)
{
    net_resolve_url(cand, out, outsz);
}

/* The SD target gets the untouched original - that is the whole point of
   that target, and it streams to SD so size costs nothing. */
static void build_url(int post, char* out, int outsz)
{
    Post* p = &posts[post];
    if (p->file[0]) {
        resolve(p->file, out, outsz);
        return;
    }
    if (p->image[0]) {
        int n = snprintf(out, outsz,
                         "https://%s/images/%s/%s",
                         net_host(), p->directory, p->image);
        if (n < 0 || n >= outsz)
            out[0] = 0;
        return;
    }
    out[0] = 0;
}

void save_request(int post, SaveDest dest)
{
    if (s.st == SAVE_ACTIVE || post < 0 || post >= post_count)
        return;

    char url[NET_URL_CAP];
    build_url(post, url, sizeof(url));
    if (dest == SAVE_DEST_ALBUM && url[0] && !url_viewable(url)) {
        /* the album needs pixels: use the sample of a WebP original */
        if (!url_viewable(posts[post].sample)) {
            set_err("file type not supported");
            s.st = SAVE_ERR;
            mark_done();
            return;
        }
        resolve(posts[post].sample, url, sizeof(url));
    }
    if (!url[0]) {
        set_err("no download url for this post");
        s.st = SAVE_ERR;
        mark_done();
        return;
    }

    /* never inherit a handle or a path from an earlier save: a stale path
       would silently overwrite the previous result */
    if (s.fp) {
        fclose(s.fp);
        s.fp = nullptr;
    }
    s.path[0] = 0;
    s.part[0] = 0;

    if (dest == SAVE_DEST_SD || dest == SAVE_DEST_AVATAR) {
        /* download beside the final name: saving a post again must not
           destroy the good copy when the second download fails */
        build_sd_path(post, dest, s.path, sizeof(s.path));
        snprintf(s.part, sizeof(s.part), "%s.part", s.path);
        s.fp = fopen(s.part, "wb");
        if (!s.fp) {
            s.part[0] = 0;
            snprintf(s_err, sizeof(s_err), "cannot write to %s",
                     dest == SAVE_DEST_AVATAR ? AVATAR_DIR : SAVE_DIR);
            s.st = SAVE_ERR;
            mark_done();
            return;
        }
    } else {
        /* stage the original, then convert from the file: buffering the
           whole transfer in RAM was the reason big originals failed on
           the 3DS, and the album canvas needs the pixels anyway */
        snprintf(s.part, sizeof(s.part), "%s", ALBUM_TMP);
        s.fp = fopen(s.part, "wb");
        if (!s.fp) {
            s.part[0] = 0;
            set_err("cannot write album temp file");
            s.st = SAVE_ERR;
            mark_done();
            return;
        }
    }

    s.dest = dest;
    s.bytes = 0;
    s_err[0] = 0;
    snprintf(s.url, sizeof(s.url), "%s", url);
    s.dl = dl_start(url, false);
    if (!s.dl) {
        set_err("download could not start");
        finish();
        s.st = SAVE_ERR;
        mark_done();
        return;
    }
    dl_set_streaming(s.dl);
    s.st = SAVE_ACTIVE;
}

/* Decode the staged file, letterbox it onto a 1280x720 canvas and hand
   it to the album. Returns true on success with s_err set on failure. */
static bool album_commit(void)
{
    char err[96] = "";
    int iw = 0, ih = 0;
    uint32_t* canvas = img_decode_file_letterbox(
        s.part, SCREEN_W, SCREEN_H, COL_VIEW, &iw, &ih, err, sizeof(err));
    if (!canvas) {
        set_err(err[0] ? err : "cannot decode staged image");
        return false;
    }

    /* the album entry keeps the source URL as user data, so a photo in
       the album can always be traced back to its post */
    char userdata[NET_URL_CAP + 1];
    size_t udlen = strlen(s.url);
    if (udlen > sizeof(userdata) - 1)
        udlen = sizeof(userdata) - 1;
    memcpy(userdata, s.url, udlen);
    userdata[udlen] = 0;

    Result rc = capssuSaveScreenShotWithUserData(
        canvas, (size_t)SCREEN_W * SCREEN_H * 4,
        AlbumReportOption_Enable,
        AlbumImageOrientation_Unknown0,
        userdata, udlen + 1, nullptr);
    free(canvas);

    if (R_FAILED(rc)) {
        snprintf(s_err, sizeof(s_err), "album save failed (0x%08X)",
                 (unsigned)rc);
        return false;
    }
    return true;
}

void save_pump(void)
{
    if (s.st != SAVE_ACTIVE || !s.dl)
        return;

    int r = dl_pump(s.dl);

    /* stream what has landed to the staged file so huge originals never
       grow the heap: the dl buffer stays at roughly one chunk. Skipped on
       DL_TIMEOUT - the reaper owns the dl then, and draining it would be
       pointless anyway. The scratch stays small: this frame runs on the
       main thread's stack. */
    if (s.fp && r != DL_TIMEOUT) {
        uint8_t scratch[16 * 1024];
        uint32_t n;
        while ((n = dl_read(s.dl, scratch, sizeof(scratch))) > 0) {
            if (fwrite(scratch, 1, n, s.fp) != n) {
                set_err("SD write failed");
                finish();
                s.st = SAVE_ERR;
                mark_done();
                return;
            }
            s.bytes += n;
        }
    }

    if (r == DL_DONE) {
        /* a full card may only show up when the last bytes are flushed */
        bool ok = s.fp && fclose(s.fp) == 0;
        s.fp = nullptr;
        if (!ok) {
            set_err("SD write failed");
        } else if (s.bytes == 0) {
            ok = false;
            set_err("download was empty");
        } else if (s.dest == SAVE_DEST_ALBUM) {
            ok = album_commit();
        } else {
            remove(s.path); /* rename does not replace on Horizon */
            ok = rename(s.part, s.path) == 0;
            if (!ok)
                set_err("cannot rename the saved file");
            s.part[0] = 0; /* complete either way: never delete it */
        }
        finish();
        s.st = ok ? SAVE_OK : SAVE_ERR;
        mark_done();
        if (ok && s.dest == SAVE_DEST_ALBUM)
            s_album_notice = true;
    } else if (r == DL_ERR) {
        set_err(dl_err(s.dl));
        finish(); /* remove partial file */
        s.st = SAVE_ERR;
        mark_done();
    } else if (r == DL_TIMEOUT) {
        /* The reaper owns the dl now, and finish() must not dl_abort it. */
        s.dl = nullptr;
        finish();
        set_err("download timed out");
        s.st = SAVE_ERR;
        mark_done();
    }
}