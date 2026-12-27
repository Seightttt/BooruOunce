// net.hpp - async HTTP(S) downloader for BooruOunce.
//
// The 3DS original drove libcurl inside a soc:: service session. The Switch
// 2 port keeps the same incremental dl_t API the rest of the app was written
// against, but each transfer runs on its own worker thread over BSD sockets
// (bsd:u) with TLS done in software by mbedTLS (2.28, from portlibs), so the
// main thread never blocks on the network. The ssl service is deliberately
// avoided: its socket-ownership semantics are unproven in homebrew, while
// mbedTLS is pure software with bundled entropy (mbedtls_hardware_poll, via
// the csrng TRNG, is already compiled into libmbedcrypto).
//
// The receive buffer is one contiguous allocation with a read offset: the
// worker appends under a mutex, the main thread consumes either byte-wise
// (dl_read/dl_consume advance the offset, used by the save streamer so huge
// originals never pile up on the heap) or as one block (dl_buf, used by the
// JSON/thumbnail/bigview paths once the transfer is done). Appends compact
// the buffer when at least half of it has been consumed, and the unconsumed
// portion is capped at 4 MiB when streaming and 32 MiB otherwise.

#pragma once

#include <cstdint>

//--- providers ----------------------------------------------------------------

/* API providers, indexed by g_provider. The host is what relative
   preview/sample/file paths (the "/xxx/yyy" form both APIs emit) have to
   be resolved against - hardcoding one of them breaks the other site. */
typedef enum
{
    API_GELBOORU, /* index.php?page=dapi, 0-based pid */
    API_MOEBOORU, /* post.json, 1-based page */
    API_DANBOORU, /* posts.json, 1-based page */
} ProviderApi;

typedef struct
{
    const char* name; /* shown in the UI */
    const char* host; /* base host for relative paths */
    ProviderApi api;
    bool adult;       /* explicit content: only offered with the 18+ setting on */
    const char* save_prefix; /* keeps equal post ids of two sites apart */
} Provider;

#define PV_COUNT 5
extern const Provider g_providers[PV_COUNT];

/* the active provider; always valid */
const Provider* provider(void);

/* active provider's host / display name; always return valid strings */
const char* net_host(void);
const char* provider_name(void);

/* Resolve an absolute, protocol-relative or root-relative post URL. Returns
   false instead of returning a truncated URL. */
bool net_resolve_url(const char* candidate, char* out, int outsz);

//--- incremental downloader ----------------------------------------------------

/* Konachan puts long tag lists in image URLs. Keep the post, redirect and
   downloader buffers at the same limit so no URL is silently truncated. */
#define NET_URL_CAP 2304

enum { DL_MORE, DL_DONE, DL_ERR, DL_TIMEOUT };

typedef struct dl_s dl_t;

/* Start a transfer on a worker thread. gzip is accepted for API
   compatibility but ignored: the worker never asks for compressed bodies.
   Returns NULL for an invalid/oversized URL or worker creation failure. */
dl_t* dl_start(const char* url, bool gzip);

/* Mark a transfer whose bytes are drained with dl_read while it runs. Its
   worker then waits for room when the buffer is full, so size is unlimited.
   Other transfers fail with "response too large" at 32 MiB. */
void dl_set_streaming(dl_t* d);

/* Pump state; returns DL_MORE while the worker runs, DL_DONE/DL_ERR once
   it finished, DL_TIMEOUT if the transfer moved no bytes for 60 s (the
   dl_pump watchdog then cancels it - after DL_TIMEOUT the dl_t must NOT be
   touched again, only the pointer dropped). Safe to call every frame. */
int dl_pump(dl_t* d);

/* Contiguous view of everything received so far. Only call after dl_pump
   reported DL_DONE/DL_ERR (the worker may still be appending otherwise).
   The pointer stays valid until the dl_t is aborted/freed. */
const uint8_t* dl_buf(const dl_t* d);
uint32_t dl_size(const dl_t* d); /* bytes received but not yet consumed */

/* Streaming read: copies up to max bytes out of the front of the queue and
   consumes them. Returns the number of bytes copied (0 when none are
   available yet). This is what keeps multi-megabyte originals off the
   heap while they are written to the SD card. */
uint32_t dl_read(dl_t* d, uint8_t* out, uint32_t max);

/* Drop n leading bytes without copying (n <= dl_size). */
void dl_consume(dl_t* d, uint32_t n);

/* Cancel and free. If the worker is still running it is asked to stop and
   reaped in the background (net_pump); the dl_t stays alive until then, so
   the pointer must not be used after this call. There is no reaper capacity
   limit: every started worker stays tracked until it is reaped. */
void dl_abort(dl_t* d);

/* Reap finished workers that have been cancelled. Call once per frame. */
void net_pump(void);

long dl_code(const dl_t* d);      /* final HTTP status, 0 if none */
const char* dl_err(const dl_t* d); /* failure reason, "" if none */

//--- lifecycle ----------------------------------------------------------------

void net_init(void); /* starts sockets + the csrng TRNG; call before dl_start */
void net_exit(void); /* cancels and joins every worker before socket teardown */

/* percent-encode for tag strings; unreserved chars pass through */
void url_encode(const char* in, char* out, int outsz);
