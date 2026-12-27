// posts.hpp - the post list and the minimal JSON scanner that fills it.
//
// All booru APIs here return brace-delimited objects, so we do not need a
// full parser - but we do need to know which braces live inside string
// literals. Tag lists routinely contain '{' and '}', and cutting an
// object short at the first one silently drops every field after it.

#pragma once

#include <cctype>
#include <cstddef>
#include <cstring>

#include "net.hpp"

/* Both APIs accept at most 100 posts per request. Results are appended in
   batches as the user browses; there is no fixed total-post ceiling. */
#define POST_BATCH_SIZE 100

typedef struct
{
    unsigned int id;
    /* safebooru sets sample:false for ~2/3 of posts yet still fills
       sample_url - often with a link to the FULL original. The big view
       therefore uses sample only when sample_ok, then prefers file_url;
       preview is only a temporary thumbnail fallback. Konachan has no
       sample key at all, so default to true and only safebooru demotes. */
    bool sample_ok;
    char directory[64];
    char image[128];
    /* Konachan's file_url/sample_url include the complete tag list and can
       exceed the old 256-byte fields. Use the downloader's URL capacity. */
    char preview[NET_URL_CAP];
    char sample[NET_URL_CAP];
    char file[NET_URL_CAP];
} Post;

extern Post* posts;       /* dynamically grown, owned by posts.cpp */
extern int post_count;

/* Drop the current result set without releasing the reusable allocation. */
void posts_clear(void);
void posts_exit(void);

/* Append the posts in one JSON response and return the number added. The
   caller clears the list first for a new query, but not for a next batch.
   When sfw is true, unsafe posts are omitted; when false, every post is
   appended. received (optional) gets the number of posts the site sent. */
int parse_posts(char* json, int* received = nullptr, bool sfw = false);

/* Check a query using the SFW-only rules. */
bool sfw_query_blocked(const char* tags);

/* False for a missing URL and for files the decoder cannot show: videos,
   ugoira archives and WebP/AVIF. These can still be saved. */
inline bool url_viewable(const char* url)
{
    if (!url || !url[0])
        return false;
    const char* end = url + strcspn(url, "?#");
    const char* dot = end;
    while (dot > url && dot[-1] != '.' && dot[-1] != '/')
        dot--;
    char ext[6] = "";
    if (dot > url && dot[-1] == '.' && end - dot < (int)sizeof(ext))
        for (int i = 0; dot + i < end; i++)
            ext[i] = (char)tolower((unsigned char)dot[i]);
    static const char* const other[] = { "mp4", "webm", "zip", "swf", "webp",
                                         "avif" };
    for (const char* o : other)
        if (!strcmp(ext, o))
            return false;
    return true;
}
