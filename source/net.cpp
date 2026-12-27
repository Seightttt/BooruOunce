// net.cpp - async HTTP(S) downloader for BooruOunce (Switch 2 port).
//
// Each transfer runs on its own worker thread: BSD socket (bsd:u), software
// TLS via mbedTLS 2.28 (MBEDTLS_SSL_VERIFY_NONE, mirroring upstream's
// CURLOPT_SSL_VERIFYPEER=0), HTTP/1.1 with Connection: close and manual
// redirect handling (max 5, like upstream's CURLOPT_MAXREDIRS).
//
// Received bytes land in one contiguous buffer with a read offset guarded by
// a mutex; the worker appends, the main thread consumes. The unconsumed
// portion is capped (DL_MAX_BUF when streaming, DL_MAX_WHOLE otherwise).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netdb.h>
#include <netinet/in.h>

#include <atomic>

#include <switch.h>

#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h> /* MBEDTLS_ERR_NET_* codes */

#include "app.hpp"
#include "net.hpp"

/* real-hardware note (from the 3DS original): the 3DS system SSL module's
   TLS handshake gets 403'd by Cloudflare (JA3 fingerprinting); software TLS
   with this Firefox UA passes. Switch 2 mbedTLS is software TLS too, but the
   fingerprint differs - verify on console, tweak ciphers if blocked. */
#define HTTP_USER_AGENT \
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:109.0) Gecko/20100101 Firefox/115.0"

/* Danbooru wants API clients to identify as such: it refuses its originals
   to the browser string above. */
#define HTTP_PLAIN_AGENT "booru-client/1.0"

static const char* user_agent(const char* host)
{
    static const char zone[] = "donmai.us";
    size_t n = strlen(host), z = sizeof(zone) - 1;
    bool danbooru = n >= z && !strcasecmp(host + n - z, zone) &&
                    (n == z || host[n - z - 1] == '.');
    return danbooru ? HTTP_PLAIN_AGENT : HTTP_USER_AGENT;
}

/* Cap on the unconsumed receive buffer of a streaming transfer (a save).
   Anything else is held whole until it is decoded. Originals shown in the big
   view routinely exceed 4 MiB, so that limit is much higher. */
#define DL_MAX_BUF   (4 * 1024 * 1024)
#define DL_MAX_WHOLE (32 * 1024 * 1024)

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define DL_CONNECT_TIMEOUT_MS 15000 /* mirrors CURLOPT_CONNECTTIMEOUT 15 */
#define DL_IDLE_TIMEOUT_MS    30000 /* mirrors CURLOPT_LOW_SPEED_* (30 s)   */
#define DL_POLL_SLICE_MS      100   /* cancel latency bound                 */
#define DL_MAX_REDIRECTS      5     /* mirrors CURLOPT_MAXREDIRS            */

/* The Switch 2 tick is 31.25 MHz, so let libounce convert. */
#define MS2TICKS(ms) armNsToTicks((uint64_t)(ms) * 1000000ULL)

/* Main-thread stall watchdog: a transfer that moves no bytes for this long
   is cancelled and abandoned with DL_TIMEOUT. The worker publishes its DNS
   cancel handle around getaddrinfo(), so even a dead DNS server can be
   stopped instead of leaving an unkillable IPC call behind. */
#define DL_STALL_MS       60000

const Provider g_providers[PV_COUNT] = {
    { "safebooru.org", "safebooru.org", API_GELBOORU, false, "" },
    { "konachan.net", "konachan.net", API_MOEBOORU, false, "" },
    { "konachan.com", "konachan.com", API_MOEBOORU, true, "konachan.com_" },
    { "yande.re", "yande.re", API_MOEBOORU, true, "yande.re_" },
    { "danbooru.donmai.us", "danbooru.donmai.us", API_DANBOORU, true,
      "danbooru_" },
};

static int provider_index(void)
{
    int i = g_provider;
    if (i < 0 || i >= PV_COUNT)
        i = 0;
    return i;
}

const Provider* provider(void)
{
    return &g_providers[provider_index()];
}

const char* net_host(void)
{
    return provider()->host;
}

const char* provider_name(void)
{
    return provider()->name;
}

bool net_resolve_url(const char* candidate, char* out, int outsz)
{
    if (!candidate || !out || outsz <= 0)
        return false;

    int n;
    if (!strncmp(candidate, "//", 2))
        n = snprintf(out, outsz, "https:%s", candidate);
    else if (candidate[0] == '/')
        n = snprintf(out, outsz, "https://%s%s", net_host(), candidate);
    else
        n = snprintf(out, outsz, "%s", candidate);

    if (n < 0 || n >= outsz) {
        out[0] = 0;
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* transfer state                                                      */
/* ------------------------------------------------------------------ */

enum { ST_RUNNING = 0, ST_DONE = 1, ST_FAILED = 2 };

struct dl_s
{
    std::atomic<int> state;  /* ST_*; worker writes, main reads via dl_pump */
    std::atomic<int> cancel; /* main -> worker: stop at the next check      */
    std::atomic<uint32_t> dns_cancel; /* published getaddrinfo cancel handle */
    std::atomic<bool> streaming; /* full buffer: wait for dl_read, don't fail */

    /* svc tick of the worker's last successful I/O; the dl_pump stall
       watchdog compares it against now to spot a transfer stuck in DNS */
    std::atomic<uint64_t> last_tick;

    long code;        /* final HTTP status; written before state goes non-zero */
    char err[128];    /* failure reason;   written before state goes non-zero   */
    char url[NET_URL_CAP]; /* transfer URL; read by the worker once at startup */

    Mutex lock;       /* guards the buffer fields below                        */
    uint8_t* buf;
    uint32_t size;    /* bytes written into buf so far                         */
    uint32_t cap;
    uint32_t off;     /* first unconsumed byte                                 */

    Thread thread;
    dl_t* next_worker; /* every started transfer, active or reaping */
};

/* Unlike a fixed reaper queue, this list also contains active transfers. It
   therefore gives net_exit a complete set to cancel and join before socketExit. */
static dl_t* s_workers = nullptr;
static bool s_net_inited = false;
static bool s_csrng_inited = false;

static void free_dl(dl_t* d)
{
    dl_t** link = &s_workers;
    while (*link) {
        if (*link == d) {
            *link = d->next_worker;
            break;
        }
        link = &(*link)->next_worker;
    }
    free(d->buf);
    free(d);
}

/* ------------------------------------------------------------------ */
/* URL parsing                                                         */
/* ------------------------------------------------------------------ */

struct url_t
{
    bool https;
    bool port_explicit;
    char host[128];
    char port[8];    /* effective port as a string ("443"/"80"/custom) */
    char path[NET_URL_CAP]; /* path + query, always starts with '/'        */
};

static bool parse_url(const char* url, url_t* u)
{
    memset(u, 0, sizeof(*u));

    const char* p = url;
    if (!strncasecmp(p, "https://", 8)) {
        p += 8;
        u->https = true;
        snprintf(u->port, sizeof(u->port), "443");
    } else if (!strncasecmp(p, "http://", 7)) {
        p += 7;
        u->https = false;
        snprintf(u->port, sizeof(u->port), "80");
    } else {
        return false;
    }

    const char* slash = strchr(p, '/');
    const char* auth_end = slash ? slash : p + strlen(p);
    /* only a ':' before the path is a port; image names may contain one */
    const char* colon = (const char*)memchr(p, ':', (size_t)(auth_end - p));
    const char* host_end = colon ? colon : auth_end;

    size_t hl = (size_t)(host_end - p);
    if (hl == 0 || hl >= sizeof(u->host))
        return false;
    memcpy(u->host, p, hl);
    u->host[hl] = 0;

    if (colon) {
        size_t pl = (size_t)(auth_end - (colon + 1));
        if (pl == 0 || pl >= sizeof(u->port))
            return false;
        memcpy(u->port, colon + 1, pl);
        u->port[pl] = 0;
        u->port_explicit = true;
    }

    int path_len;
    if (slash)
        path_len = snprintf(u->path, sizeof(u->path), "%s", slash);
    else
        path_len = snprintf(u->path, sizeof(u->path), "/");
    if (path_len < 0 || (size_t)path_len >= sizeof(u->path))
        return false;
    return true;
}

/* Resolve a redirect Location against the current URL (absolute, root-
   relative or plain relative all handled). False means the result would not
   fit; never turn that into a valid-looking but truncated request. */
static bool resolve_location(const char* loc, const url_t* cur, char* out, size_t outsz)
{
    int n = 0;
    if (!strncasecmp(loc, "https://", 8) || !strncasecmp(loc, "http://", 7)) {
        n = snprintf(out, outsz, "%s", loc);
    } else {
        const char* scheme = cur->https ? "https" : "http";
        const char* colon = cur->port_explicit ? ":" : "";
        const char* port = cur->port_explicit ? cur->port : "";

        if (loc[0] == '/') {
            n = snprintf(out, outsz, "%s://%s%s%s%s", scheme, cur->host,
                         colon, port, loc);
        } else {
            /* Replace the last path segment. dir retains its trailing slash,
               so do not add another one in the format string. */
            char dir[NET_URL_CAP];
            int dir_len = snprintf(dir, sizeof(dir), "%s", cur->path);
            if (dir_len < 0 || (size_t)dir_len >= sizeof(dir))
                return false;
            char* ls = strrchr(dir, '/');
            if (ls)
                ls[1] = 0;
            else
                dir[0] = 0;
            n = snprintf(out, outsz, "%s://%s%s%s%s%s", scheme, cur->host,
                         colon, port, dir, loc);
        }
    }

    if (n < 0 || (size_t)n >= outsz) {
        out[0] = 0;
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* connection layer (socket + optional TLS), cancel-aware              */
/* ------------------------------------------------------------------ */

enum { CONN_OK = 0, CONN_ERR = -1, CONN_TIMEOUT = -2, CONN_CANCELLED = -3 };

struct conn_t
{
    int fd;
    bool tls;
    mbedtls_ssl_context* ssl; /* NULL for plain HTTP */
    dl_t* d;
    uint32_t idle_ms; /* consecutive no-progress time; low-speed timeout */
};

static bool conn_cancelled(conn_t* c)
{
    return c->d->cancel.load(std::memory_order_relaxed) != 0;
}

/* mbedTLS BIO callbacks: poll in 100 ms slices so a cancelled transfer
   stops within ~100 ms and a silent peer eventually trips the idle cap. */
static int tls_send(void* vctx, const unsigned char* buf, size_t len)
{
    conn_t* c = (conn_t*)vctx;
    for (;;) {
        if (conn_cancelled(c))
            return MBEDTLS_ERR_NET_CONN_RESET;
        ssize_t n = send(c->fd, buf, len, MSG_NOSIGNAL);
        if (n >= 0) {
            c->idle_ms = 0;
            c->d->last_tick.store(svcGetSystemTick(), std::memory_order_relaxed);
            return (int)n;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            struct pollfd pfd = { c->fd, POLLOUT, 0 };
            int pr = poll(&pfd, 1, DL_POLL_SLICE_MS);
            if (pr > 0)
                continue;
            if (pr == 0) {
                c->idle_ms += DL_POLL_SLICE_MS;
                if (c->idle_ms > DL_IDLE_TIMEOUT_MS)
                    return MBEDTLS_ERR_NET_SEND_FAILED;
                continue;
            }
        }
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
}

static int tls_recv(void* vctx, unsigned char* buf, size_t len)
{
    conn_t* c = (conn_t*)vctx;
    for (;;) {
        if (conn_cancelled(c))
            return MBEDTLS_ERR_NET_CONN_RESET;
        ssize_t n = recv(c->fd, buf, len, 0);
        if (n > 0) {
            c->idle_ms = 0;
            c->d->last_tick.store(svcGetSystemTick(), std::memory_order_relaxed);
            return (int)n;
        }
        if (n == 0)
            return MBEDTLS_ERR_NET_CONN_RESET; /* clean close; stream maps to EOF */
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            struct pollfd pfd = { c->fd, POLLIN, 0 };
            int pr = poll(&pfd, 1, DL_POLL_SLICE_MS);
            if (pr > 0)
                continue;
            if (pr == 0) {
                c->idle_ms += DL_POLL_SLICE_MS;
                if (c->idle_ms > DL_IDLE_TIMEOUT_MS)
                    return MBEDTLS_ERR_NET_RECV_FAILED;
                continue;
            }
        }
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
}

static void conn_close(conn_t* c)
{
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
}

/* send everything; CONN_* on failure/cancel */
static int conn_send(conn_t* c, const void* data, size_t len)
{
    const unsigned char* p = (const unsigned char*)data;
    size_t left = len;
    while (left > 0) {
        if (conn_cancelled(c))
            return CONN_CANCELLED;
        if (c->tls) {
            int n = mbedtls_ssl_write(c->ssl, p, left);
            if (n == MBEDTLS_ERR_SSL_WANT_WRITE || n == MBEDTLS_ERR_SSL_WANT_READ)
                continue; /* BIO already sliced with poll; just retry */
            if (n < 0)
                return c->idle_ms >= DL_IDLE_TIMEOUT_MS ? CONN_TIMEOUT : CONN_ERR;
            p += n;
            left -= (size_t)n;
            continue;
        }
        ssize_t r = send(c->fd, p, left, MSG_NOSIGNAL);
        if (r >= 0) {
            c->idle_ms = 0;
            c->d->last_tick.store(svcGetSystemTick(), std::memory_order_relaxed);
            p += (size_t)r;
            left -= (size_t)r;
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            struct pollfd pfd = { c->fd, POLLOUT, 0 };
            int pr = poll(&pfd, 1, DL_POLL_SLICE_MS);
            if (pr < 0)
                return CONN_ERR;
            if (pr == 0) {
                c->idle_ms += DL_POLL_SLICE_MS;
                if (c->idle_ms > DL_IDLE_TIMEOUT_MS)
                    return CONN_TIMEOUT;
            }
            continue;
        }
        return CONN_ERR;
    }
    return CONN_OK;
}

/* receive up to len bytes; >0 data, 0 EOF, CONN_* on failure/cancel */
static int conn_recv(conn_t* c, void* buf, size_t len)
{
    if (conn_cancelled(c))
        return CONN_CANCELLED;
    if (c->tls) {
        int n;
        for (;;) {
            n = mbedtls_ssl_read(c->ssl, (unsigned char*)buf, len);
            if (n != MBEDTLS_ERR_SSL_WANT_READ && n != MBEDTLS_ERR_SSL_WANT_WRITE)
                break;
            if (conn_cancelled(c))
                return CONN_CANCELLED;
        }
        if (n == MBEDTLS_ERR_NET_CONN_RESET)
            return 0; /* peer closed: EOF for the stream layer */
        if (n < 0)
            return c->idle_ms >= DL_IDLE_TIMEOUT_MS ? CONN_TIMEOUT : CONN_ERR;
        c->idle_ms = 0;
        return n;
    }
    for (;;) {
        ssize_t r = recv(c->fd, buf, len, 0);
        if (r > 0) {
            c->idle_ms = 0;
            c->d->last_tick.store(svcGetSystemTick(), std::memory_order_relaxed);
            return (int)r;
        }
        if (r == 0)
            return 0;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            struct pollfd pfd = { c->fd, POLLIN, 0 };
            int pr = poll(&pfd, 1, DL_POLL_SLICE_MS);
            if (pr < 0)
                return CONN_ERR;
            if (pr == 0) {
                c->idle_ms += DL_POLL_SLICE_MS;
                if (c->idle_ms > DL_IDLE_TIMEOUT_MS)
                    return CONN_TIMEOUT;
            }
            if (conn_cancelled(c))
                return CONN_CANCELLED;
            continue;
        }
        return CONN_ERR;
    }
}

/* ------------------------------------------------------------------ */
/* stream layer: peek buffer with line / exact-count reads             */
/* ------------------------------------------------------------------ */

struct stream_t
{
    conn_t* c;
    unsigned char peek[4096];
    int pos; /* next unread byte */
    int len; /* valid bytes      */
    int eof;
    int err; /* CONN_* of the failure, CONN_OK while healthy */
};

/* >0 bytes available, 0 EOF, CONN_* on failure/cancel */
static int stream_fill(stream_t* s)
{
    if (s->pos < s->len)
        return s->len - s->pos;
    if (s->eof)
        return 0;
    int n = conn_recv(s->c, s->peek, sizeof(s->peek));
    if (n > 0) {
        s->pos = 0;
        s->len = n;
        return n;
    }
    if (n == 0) {
        s->eof = 1;
        s->pos = 0;
        s->len = 0;
        return 0;
    }
    s->err = n;
    return n;
}

static int stream_getc(stream_t* s)
{
    if (s->pos >= s->len) {
        int n = stream_fill(s);
        if (n <= 0)
            return -1;
    }
    return s->peek[s->pos++];
}

/* Read one line (terminated by '\n'); trailing CR/LF stripped.
   Returns the length (0 for an empty line) or -1 at EOF/error.
   Lines longer than max-1 are truncated, never rejected. */
static int stream_readline(stream_t* s, char* out, int max)
{
    int o = 0;
    for (;;) {
        int ch = stream_getc(s);
        if (ch < 0)
            return -1;
        if (ch == '\n')
            break;
        if (o < max - 1)
            out[o++] = (char)ch;
    }
    out[o] = 0;
    if (o > 0 && out[o - 1] == '\r')
        out[--o] = 0;
    return o;
}

typedef int (*sink_fn)(void* ctx, const uint8_t* data, uint32_t len);

/* Read exactly n bytes through sink. CONN_OK on success, CONN_ERR on early
   EOF, CONN_* on failure/cancel, -4 if the sink refused (buffer overflow). */
static int stream_read_sink(stream_t* s, uint64_t n, sink_fn sink, void* sctx)
{
    while (n > 0) {
        if (s->pos >= s->len) {
            int f = stream_fill(s);
            if (f < 0)
                return f;
            if (f == 0)
                return CONN_ERR; /* connection closed early */
        }
        uint64_t have = (uint64_t)(s->len - s->pos);
        uint32_t take = (uint32_t)(have < n ? have : n);
        int r = sink(sctx, s->peek + s->pos, take);
        if (r < 0)
            return -4;
        s->pos += (int)take;
        n -= take;
    }
    return CONN_OK;
}

/* case-insensitive substring search (newlib has no strcasestr) */
static bool ci_has(const char* hay, const char* needle)
{
    size_t nl = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < nl && hay[i] &&
               tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nl)
            return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* receive buffer (worker appends, main consumes)                      */
/* ------------------------------------------------------------------ */

/* 0 on success, -1 on overflow/OOM. A streaming transfer is never too large:
   when the main thread falls behind (slow SD card, a decode, the system
   keyboard) the worker waits here for room instead. */
static int buf_append(dl_t* d, const uint8_t* data, uint32_t len)
{
    const bool streaming = d->streaming.load();
    const uint32_t limit = streaming ? DL_MAX_BUF : DL_MAX_WHOLE;
    uint32_t need;
    for (;;) {
        mutexLock(&d->lock);

        /* compact once at least half of the buffer has been consumed, or
           when the consumed part is the only room left */
        if (d->off > 0 &&
            (d->off * 2 >= d->cap || d->size + len > d->cap)) {
            uint32_t rem = d->size - d->off;
            memmove(d->buf, d->buf + d->off, rem);
            d->size = rem;
            d->off = 0;
        }

        need = d->size + len;
        if (need <= d->cap || d->cap < limit)
            break;
        mutexUnlock(&d->lock);

        if (!streaming || d->cancel.load(std::memory_order_relaxed))
            return -1;
        /* waiting on us, not on the network: keep the watchdog quiet */
        d->last_tick.store(svcGetSystemTick(), std::memory_order_relaxed);
        svcSleepThread(5 * 1000 * 1000);
    }

    if (need > d->cap) {
        uint32_t cap = d->cap ? d->cap : 32 * 1024;
        while (need > cap)
            cap *= 2;
        uint8_t* nb = (uint8_t*)realloc(d->buf, cap);
        if (!nb) {
            mutexUnlock(&d->lock);
            return -1;
        }
        d->buf = nb;
        d->cap = cap;
    }
    memcpy(d->buf + d->size, data, len);
    d->size += len;
    mutexUnlock(&d->lock);
    return 0;
}

static int buf_append_sink(void* ctx, const uint8_t* data, uint32_t len)
{
    return buf_append((dl_t*)ctx, data, len) == 0 ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* TLS context holder (per connection; redirects get fresh ones)       */
/* ------------------------------------------------------------------ */

struct tls_ctx_t
{
    bool on;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_ssl_config conf;
    mbedtls_ssl_context ssl;
};

static void tls_ctx_init(tls_ctx_t* t)
{
    memset(t, 0, sizeof(*t));
    t->on = false;
}

static void tls_ctx_free(tls_ctx_t* t)
{
    if (!t->on)
        return;
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    mbedtls_ctr_drbg_free(&t->drbg);
    mbedtls_entropy_free(&t->entropy);
    t->on = false;
}

/* ------------------------------------------------------------------ */
/* worker                                                              */
/* ------------------------------------------------------------------ */

static void fail(dl_t* d, long code, const char* msg)
{
    d->code = code;
    snprintf(d->err, sizeof(d->err), "%s", msg);
    d->state.store(ST_FAILED);
}

static void fail_conn(dl_t* d, long code, int rc)
{
    switch (rc) {
    case CONN_CANCELLED: fail(d, code, "cancelled"); break;
    case CONN_TIMEOUT:   fail(d, code, "connection timed out"); break;
    default:             fail(d, code, "network error"); break;
    }
}

static void fail_stream(dl_t* d, stream_t* s, long code)
{
    if (s->err == CONN_CANCELLED)
        fail(d, code, "cancelled");
    else if (s->err == CONN_TIMEOUT)
        fail(d, code, "connection timed out");
    else if (s->eof)
        fail(d, code, "connection closed early");
    else
        fail(d, code, "network error");
}

/* resolver cancel handles are thread-local: the worker publishes the handle
   it obtained immediately before getaddrinfo(), and the cancelling thread
   cancels that handle. If cancellation won the publication race, the worker
   does the cancellation itself before entering getaddrinfo(). */
static void request_dns_cancel(dl_t* d)
{
    uint32_t handle = d->dns_cancel.load(std::memory_order_acquire);
    if (handle != 0)
        resolverCancel(handle);
}

static void cancel_worker(dl_t* d)
{
    d->cancel.store(1, std::memory_order_release);
    request_dns_cancel(d);
}

enum { ATT_OK, ATT_REDIRECT, ATT_FAIL };

/* One connect -> request -> response attempt. On success the dl_t is put
   into ST_DONE with the status code; on redirect next_url is filled and
   ATT_REDIRECT returned; on failure fail() has run and ATT_FAIL returned.
   All locals are declared up front: the cleanup gotos must not jump over
   an initializer (C++ forbids that). */
static int do_attempt(dl_t* d, url_t* cur, char* next_url, size_t next_sz)
{
    long code = 0;
    long content_length = -1;
    bool chunked = false;
    bool redirect = false;
    bool overflow = false;
    int body_rc = CONN_OK;
    char location[NET_URL_CAP];

    struct addrinfo hints;
    struct addrinfo* ai = NULL;
    int fd = -1;
    int fl;
    bool connected = false;
    uint32_t waited = 0;
    int cr;
    int conn_errno;
    uint32_t dns_handle;
    int gai;

    tls_ctx_t tc;
    conn_t c;

    size_t plen;
    char* req = NULL;
    int src;

    stream_t s;
    char line[NET_URL_CAP];

    location[0] = 0;

    /* --- DNS --- */
    if (d->cancel.load(std::memory_order_acquire)) {
        fail(d, 0, "cancelled");
        return ATT_FAIL;
    }
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    /* getaddrinfo() consumes the current thread's resolver handle and clears
       it on return. Publish our copy for cancel_worker(), and cover the case
       where cancellation happened just before the handle was published. */
    dns_handle = resolverGetCancelHandle();
    if (dns_handle == 0) {
        fail(d, 0, "DNS lookup failed");
        return ATT_FAIL;
    }
    d->dns_cancel.store(dns_handle, std::memory_order_release);
    if (d->cancel.load(std::memory_order_acquire))
        request_dns_cancel(d);

    gai = getaddrinfo(cur->host, cur->port, &hints, &ai);
    d->dns_cancel.store(0, std::memory_order_release);
    if (d->cancel.load(std::memory_order_acquire)) {
        if (ai)
            freeaddrinfo(ai);
        fail(d, 0, "cancelled");
        return ATT_FAIL;
    }
    if (gai != 0 || !ai) {
        if (ai)
            freeaddrinfo(ai);
        fail(d, 0, "DNS lookup failed");
        return ATT_FAIL;
    }

    fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) {
        freeaddrinfo(ai);
        fail(d, 0, "socket create failed");
        return ATT_FAIL;
    }
    fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0)
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    /* --- connect, in 100 ms slices so cancel stays responsive --- */
    cr = connect(fd, ai->ai_addr, ai->ai_addrlen);
    conn_errno = errno;
    freeaddrinfo(ai);
    ai = NULL;
    if (cr == 0) {
        connected = true;
    } else if (conn_errno == EINPROGRESS) {
        while (waited < DL_CONNECT_TIMEOUT_MS) {
            if (d->cancel.load(std::memory_order_relaxed)) {
                close(fd);
                fail(d, 0, "cancelled");
                return ATT_FAIL;
            }
            struct pollfd pfd = { fd, POLLOUT, 0 };
            int pr = poll(&pfd, 1, DL_POLL_SLICE_MS);
            if (pr < 0) {
                close(fd);
                fail(d, 0, "network error");
                return ATT_FAIL;
            }
            if (pr > 0) {
                int serr = 0;
                socklen_t sl = sizeof(serr);
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &serr, &sl);
                if (serr != 0) {
                    close(fd);
                    fail(d, 0, serr == ECONNREFUSED ? "connection refused"
                                                    : "connect failed");
                    return ATT_FAIL;
                }
                connected = true;
                break;
            }
            waited += DL_POLL_SLICE_MS;
        }
        if (!connected) {
            close(fd);
            fail(d, 0, "connect timeout");
            return ATT_FAIL;
        }
    } else {
        close(fd);
        fail(d, 0, "connect failed");
        return ATT_FAIL;
    }

    /* --- TLS setup (https only) --- */
    tls_ctx_init(&tc);
    c.fd = fd;
    c.tls = cur->https;
    c.ssl = NULL;
    c.d = d;
    c.idle_ms = 0;

    if (cur->https) {
        tc.on = true;
        mbedtls_entropy_init(&tc.entropy);
        mbedtls_ctr_drbg_init(&tc.drbg);
        mbedtls_ssl_config_init(&tc.conf);
        mbedtls_ssl_init(&tc.ssl);

        static const unsigned char pers[] = "booruounce-nx";
        int trc = mbedtls_ctr_drbg_seed(&tc.drbg, mbedtls_entropy_func, &tc.entropy,
                                        pers, sizeof(pers) - 1);
        if (trc == 0)
            trc = mbedtls_ssl_config_defaults(&tc.conf, MBEDTLS_SSL_IS_CLIENT,
                                              MBEDTLS_SSL_TRANSPORT_STREAM,
                                              MBEDTLS_SSL_PRESET_DEFAULT);
        if (trc == 0) {
            /* upstream runs with VERIFYPEER=0/VERIFYHOST=0; there is no CA
               bundle for Switch homebrew, so verification stays off */
            mbedtls_ssl_conf_authmode(&tc.conf, MBEDTLS_SSL_VERIFY_NONE);
            mbedtls_ssl_conf_rng(&tc.conf, mbedtls_ctr_drbg_random, &tc.drbg);
            trc = mbedtls_ssl_setup(&tc.ssl, &tc.conf);
        }
        if (trc == 0)
            trc = mbedtls_ssl_set_hostname(&tc.ssl, cur->host); /* SNI */
        if (trc == 0)
            mbedtls_ssl_set_bio(&tc.ssl, &c, tls_send, tls_recv, NULL);
        for (;;) {
            if (d->cancel.load(std::memory_order_relaxed)) {
                trc = MBEDTLS_ERR_NET_CONN_RESET;
                break;
            }
            trc = mbedtls_ssl_handshake(&tc.ssl);
            if (trc != MBEDTLS_ERR_SSL_WANT_READ &&
                trc != MBEDTLS_ERR_SSL_WANT_WRITE)
                break;
        }
        if (trc != 0) {
            char msg[128];
            if (d->cancel.load(std::memory_order_relaxed))
                snprintf(msg, sizeof(msg), "cancelled");
            else
                mbedtls_strerror(trc, msg, sizeof(msg));
            fail(d, 0, msg);
            goto fail_tls;
        }
        c.ssl = &tc.ssl;
    }

    /* --- request (no Accept-Encoding: identity bodies only) --- */
    plen = strlen(cur->path);
    req = (char*)malloc(plen + 512);
    if (!req) {
        fail(d, 0, "out of memory");
        goto fail_tls;
    }
    snprintf(req, plen + 512,
             "GET %s HTTP/1.1\r\n"
             "Host: %s%s%s\r\n"
             "User-Agent: %s\r\n"
             "Accept: */*\r\n"
             "Connection: close\r\n"
             "\r\n",
             cur->path, cur->host,
             cur->port_explicit ? ":" : "", cur->port_explicit ? cur->port : "",
             user_agent(cur->host));
    src = conn_send(&c, req, strlen(req));
    free(req);
    req = NULL;
    if (src != CONN_OK) {
        fail_conn(d, 0, src);
        goto fail_tls;
    }

    /* --- response head --- */
    memset(&s, 0, sizeof(s));
    s.c = &c;

    if (stream_readline(&s, line, sizeof(line)) < 0) {
        fail_stream(d, &s, code);
        goto fail_tls;
    }
    {
        const char* sp = strchr(line, ' ');
        code = sp ? atol(sp + 1) : 0;
    }

    for (;;) {
        int ll = stream_readline(&s, line, sizeof(line));
        if (ll < 0) {
            fail_stream(d, &s, code);
            goto fail_tls;
        }
        if (line[0] == 0)
            break; /* end of headers */
        if (!strncasecmp(line, "content-length:", 15)) {
            content_length = atol(line + 15);
        } else if (!strncasecmp(line, "transfer-encoding:", 18)) {
            if (ci_has(line, "chunked"))
                chunked = true;
        } else if (!strncasecmp(line, "location:", 9)) {
            /* a full line buffer means the URL was cut short: following it
               would request something else entirely */
            if (ll >= (int)sizeof(line) - 1) {
                fail(d, code, "redirect URL too long");
                goto fail_tls;
            }
            const char* v = line + 9;
            while (*v == ' ' || *v == '\t')
                v++;
            snprintf(location, sizeof(location), "%s", v);
        }
    }

    /* --- redirect? (the connection is closed either way) --- */
    if ((code == 301 || code == 302 || code == 303 || code == 307 ||
         code == 308) &&
        location[0]) {
        redirect = true;
        goto done;
    }

    /* --- body --- */
    if (chunked) {
        for (;;) {
            char csline[64];
            if (stream_readline(&s, csline, sizeof(csline)) < 0) {
                body_rc = s.err ? s.err : CONN_ERR;
                break;
            }
            unsigned long csz = strtoul(csline, NULL, 16); /* ignores ;ext */
            if (csz == 0) {
                /* trailers until a blank line (or EOF) */
                for (;;) {
                    if (stream_readline(&s, csline, sizeof(csline)) < 0)
                        break;
                    if (csline[0] == 0)
                        break;
                }
                break;
            }
            if (csz > 64UL * 1024 * 1024) {
                body_rc = CONN_ERR;
                break;
            }
            body_rc = stream_read_sink(&s, csz, buf_append_sink, d);
            if (body_rc == -4) {
                body_rc = CONN_ERR;
                overflow = true;
                break;
            }
            if (body_rc != CONN_OK)
                break;
            stream_readline(&s, csline, sizeof(csline)); /* trailing CRLF */
        }
    } else if (content_length > 0) {
        body_rc = stream_read_sink(&s, (uint64_t)content_length, buf_append_sink, d);
        if (body_rc == -4) {
            body_rc = CONN_ERR;
            overflow = true;
        }
    } else if (content_length < 0) {
        /* no length known: read until the peer closes */
        for (;;) {
            int f;
            if (s.pos >= s.len) {
                f = stream_fill(&s);
                if (f < 0) {
                    body_rc = f;
                    break;
                }
                if (f == 0)
                    break; /* clean EOF */
            } else {
                f = s.len - s.pos;
            }
            {
                uint32_t have = (uint32_t)f;
                if (buf_append(d, s.peek + s.pos, have) != 0) {
                    body_rc = CONN_ERR;
                    overflow = true;
                    break;
                }
                s.pos += (int)have;
            }
        }
    }

done:
    conn_close(&c);
    tls_ctx_free(&tc);

    if (redirect) {
        if (!resolve_location(location, cur, next_url, next_sz)) {
            fail(d, code, "redirect URL too long");
            return ATT_FAIL;
        }
        return ATT_REDIRECT;
    }
    if (body_rc != CONN_OK) {
        if (overflow)
            fail(d, code, "response too large");
        else
            fail_conn(d, code, body_rc);
        return ATT_FAIL;
    }
    d->code = code;
    d->err[0] = 0;
    if (code != 200) /* dl_pump reports this as DL_ERR; say why */
        snprintf(d->err, sizeof(d->err), "http %ld", code);
    d->state.store(ST_DONE);
    return ATT_OK;

fail_tls:
    conn_close(&c);
    tls_ctx_free(&tc);
    return ATT_FAIL;
}

static void worker_run(dl_t* d)
{
    url_t cur;
    if (!parse_url(d->url, &cur)) {
        fail(d, 0, "bad URL");
        return;
    }

    char next_url[NET_URL_CAP];
    int redirects = 0;

    for (;;) {
        int r = do_attempt(d, &cur, next_url, sizeof(next_url));
        if (r != ATT_REDIRECT)
            return; /* OK or FAIL: the state is already terminal */
        if (++redirects > DL_MAX_REDIRECTS) {
            fail(d, 0, "too many redirects");
            return;
        }
        if (!parse_url(next_url, &cur)) {
            fail(d, 0, "bad redirect URL");
            return;
        }
    }
}

static void worker_entry(void* arg)
{
    dl_t* d = (dl_t*)arg;
    worker_run(d);
    /* defensive: a transfer must never be left in ST_RUNNING */
    if (d->state.load() == ST_RUNNING)
        fail(d, 0, "worker died");
}

/* ------------------------------------------------------------------ */
/* public API                                                          */
/* ------------------------------------------------------------------ */

dl_t* dl_start(const char* url, bool gzip)
{
    (void)gzip; /* this port never asks for compressed bodies */
    if (!s_net_inited || !url || strlen(url) >= NET_URL_CAP)
        return NULL;

    dl_t* d = (dl_t*)calloc(1, sizeof(*d));
    if (!d)
        return NULL;
    d->state.store(ST_RUNNING);
    d->cancel.store(0);
    d->dns_cancel.store(0);
    d->streaming.store(false);
    mutexInit(&d->lock);
    snprintf(d->url, sizeof(d->url), "%s", url);
    d->last_tick.store(svcGetSystemTick());

    Result rc = threadCreate(&d->thread, worker_entry, d, NULL, 0x40000, 0x28, -2);
    if (R_FAILED(rc)) {
        free_dl(d);
        return NULL;
    }
    rc = threadStart(&d->thread);
    if (R_FAILED(rc)) {
        threadClose(&d->thread);
        free_dl(d);
        return NULL;
    }
    d->next_worker = s_workers;
    s_workers = d;
    return d;
}

void dl_set_streaming(dl_t* d)
{
    if (d)
        d->streaming.store(true);
}

/* Reap cancelled transfers whose workers have finished. Every started worker
   remains in s_workers until this point, so there is no fixed reaper capacity
   and no transfer can silently escape shutdown tracking. */
void net_pump(void)
{
    dl_t* d = s_workers;
    while (d) {
        dl_t* next = d->next_worker;
        if (d->cancel.load(std::memory_order_acquire) &&
            d->state.load(std::memory_order_acquire) != ST_RUNNING) {
            threadWaitForExit(&d->thread);
            threadClose(&d->thread);
            free_dl(d);
        }
        d = next;
    }
}

/* Ask a still-running dl_t to stop. The worker owns it until net_pump or
   net_exit reaps it, so the caller must drop its pointer. */
static void zombify(dl_t* d)
{
    cancel_worker(d);
}

int dl_pump(dl_t* d)
{
    if (!d)
        return DL_ERR;
    net_pump();
    int st = d->state.load();
    if (st == ST_RUNNING) {
        /* Stall watchdog: the worker's own idle timeout covers the socket.
           If no byte has moved for DL_STALL_MS, cancel the transfer (including
           an in-flight getaddrinfo) and hand it to the reaper; the caller gets
           DL_TIMEOUT and must NOT touch the dl_t again. */
        /* Read last_tick first: the worker may store a newer one meanwhile,
           and a "now" older than it would wrap to a huge stall. */
        uint64_t last = d->last_tick.load(std::memory_order_acquire);
        uint64_t now = svcGetSystemTick();
        if (now > last && now - last > MS2TICKS(DL_STALL_MS)) {
            zombify(d);
            return DL_TIMEOUT;
        }
        return DL_MORE;
    }
    if (st == ST_DONE)
        return d->code == 200 ? DL_DONE : DL_ERR;
    return DL_ERR;
}

const uint8_t* dl_buf(const dl_t* d)
{
    /* only call once dl_pump reported a terminal state (see net.hpp);
       off is written by the main thread alone, size by the worker alone */
    return d && d->buf ? d->buf + d->off : NULL;
}

uint32_t dl_size(const dl_t* d)
{
    return d ? d->size - d->off : 0;
}

uint32_t dl_read(dl_t* d, uint8_t* out, uint32_t max)
{
    if (!d || max == 0)
        return 0;
    mutexLock(&d->lock);
    uint32_t avail = d->size - d->off;
    if (avail > max)
        avail = max;
    if (avail)
        memcpy(out, d->buf + d->off, avail);
    d->off += avail;
    mutexUnlock(&d->lock);
    return avail;
}

void dl_consume(dl_t* d, uint32_t n)
{
    if (!d || n == 0)
        return;
    mutexLock(&d->lock);
    uint32_t avail = d->size - d->off;
    if (n > avail)
        n = avail;
    d->off += n;

    uint32_t un = d->size - d->off;
    if (un == 0) {
        d->off = 0;
        d->size = 0;
        /* shrink to free heap after streaming is done (as upstream) */
        if (d->cap > 64 * 1024) {
            uint8_t* shrunk = (uint8_t*)realloc(d->buf, 32 * 1024);
            if (shrunk) {
                d->buf = shrunk;
                d->cap = 32 * 1024;
            }
        }
    } else if (d->cap > 64 * 1024 && un < d->cap / 4) {
        /* compact, then halve (mirrors upstream's memmove + shrink) */
        memmove(d->buf, d->buf + d->off, un);
        d->size = un;
        d->off = 0;
        uint32_t new_cap = d->cap / 2;
        if (new_cap < un * 2)
            new_cap = un * 2;
        if (new_cap < 32 * 1024)
            new_cap = 32 * 1024;
        uint8_t* shrunk = (uint8_t*)realloc(d->buf, new_cap);
        if (shrunk) {
            d->buf = shrunk;
            d->cap = new_cap;
        }
    }
    mutexUnlock(&d->lock);
}

void dl_abort(dl_t* d)
{
    if (!d)
        return;
    if (d->state.load() != ST_RUNNING) {
        /* the worker already finished: reap inline and free, mirroring the
           3DS original's dl_abort-as-free */
        threadWaitForExit(&d->thread);
        threadClose(&d->thread);
        free_dl(d);
        return;
    }
    zombify(d);
}

long dl_code(const dl_t* d)
{
    return d ? d->code : 0;
}

const char* dl_err(const dl_t* d)
{
    if (!d || !d->err[0])
        return "unknown error";
    return d->err;
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                           */
/* ------------------------------------------------------------------ */

void net_init(void)
{
    if (s_net_inited)
        return;
    socketInitializeDefault();
    /* The portlibs mbedtls_hardware_poll shim pulls bytes from the csrng
       TRNG but ignores csrngGetRandomBytes' result, so without
       csrngInitialize() the service handle is invalid and every "random"
       byte handed to mbedTLS is uninitialized memory. If the service will
       not open, TLS still runs on the shim - no worse than before. */
    s_csrng_inited = (csrngInitialize() == 0);
    s_net_inited = true;
}

void net_exit(void)
{
    if (!s_net_inited)
        return;

    /* Cancel every worker, including transfers whose callers dropped their
       pointers after DL_TIMEOUT. Then join and close every thread before
       socketExit(): no worker may still touch the BSD or resolver services
       during teardown. DNS cancellation and the socket poll slices bound the
       workers' stop latency; a bounded wait that leaves them alive is unsafe. */
    for (dl_t* d = s_workers; d; d = d->next_worker)
        cancel_worker(d);

    while (s_workers) {
        dl_t* d = s_workers;
        cancel_worker(d); /* also cover a DNS handle published after the pass */
        threadWaitForExit(&d->thread);
        threadClose(&d->thread);
        free_dl(d);
    }

    socketExit();
    if (s_csrng_inited) {
        csrngExit();
        s_csrng_inited = false;
    }
    s_net_inited = false;
}

/* ------------------------------------------------------------------ */

void url_encode(const char* in, char* out, int outsz)
{
    static const char hex[] = "0123456789ABCDEF";
    int o = 0;
    for (; *in; in++) {
        /* worst case a character costs 3 bytes, plus the terminator */
        if (o + 4 > outsz)
            break;
        unsigned char c = (unsigned char)*in;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~')
            out[o++] = (char)c;
        else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    if (outsz > 0)
        out[o] = 0;
}