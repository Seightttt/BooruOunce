// posts.cpp - minimal string-aware JSON scanner for the booru APIs.

#include "posts.hpp"

#include <cstdlib>
#include <cstring>
#include <climits>
#include <cctype>

Post* posts = nullptr;
int post_count = 0;
static int post_capacity = 0;

void posts_clear(void)
{
    post_count = 0;
}

void posts_exit(void)
{
    free(posts);
    posts = nullptr;
    post_count = 0;
    post_capacity = 0;
}

static bool reserve_posts(int needed)
{
    if (needed <= post_capacity)
        return true;
    if (needed < 0 || (size_t)needed > (size_t)-1 / sizeof(Post))
        return false;

    int new_capacity = post_capacity ? post_capacity : POST_BATCH_SIZE;
    while (new_capacity < needed) {
        if (new_capacity > INT_MAX / 2) {
            new_capacity = needed;
            break;
        }
        new_capacity *= 2;
    }
    if ((size_t)new_capacity > (size_t)-1 / sizeof(Post))
        new_capacity = needed;

    Post* grown = (Post*)realloc(posts, (size_t)new_capacity * sizeof(*posts));
    if (!grown)
        return false;
    posts = grown;
    post_capacity = new_capacity;
    return true;
}

static const char* skip_ws(const char* p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    return p;
}

/* Copy the string literal starting at p (which must point at '"') into
   out, unescaping the handful of escapes these APIs emit. Returns a
   pointer just past the closing quote. Pass out == NULL to skip. */
static const char* jstr(const char* p, char* out, int outsz)
{
    if (*p != '"') {
        if (out && outsz > 0)
            out[0] = 0;
        return p;
    }
    p++;
    int n = 0;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p;
        if (c == '\\' && p[1]) {
            p++;
            if (*p == 'n') c = '\n';
            else if (*p == 't') c = '\t';
            else if (*p == 'r') c = '\r';
            else c = (unsigned char)*p;
        }
        if (out && n < outsz - 1)
            out[n++] = (char)c;
        p++;
    }
    if (out && outsz > 0)
        out[n] = 0;
    if (*p == '"')
        p++;
    return p;
}

/* Advance past one JSON value of any type. */
static const char* jskip(const char* p)
{
    p = skip_ws(p);
    if (*p == '"')
        return jstr(p, NULL, 0);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        while (*p) {
            if (*p == '"') {
                p = jstr(p, NULL, 0);
                continue;
            }
            if (*p == '{' || *p == '[')
                depth++;
            else if (*p == '}' || *p == ']') {
                depth--;
                if (depth == 0)
                    return p + 1;
            }
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ')
        p++;
    return p;
}

/* Copy one JSON value into out as text, whether or not it is quoted.
   These APIs are not consistent: safebooru returns "directory":3921 as a
   bare number while konachan omits the field entirely. Accepting only
   quoted strings would leave the cursor parked on a number, and the next
   key check would then abort the whole object. */
static const char* jval(const char* p, char* out, int outsz)
{
    p = skip_ws(p);
    if (*p == '"')
        return jstr(p, out, outsz);
    if (!out || outsz <= 0)
        return jskip(p);
    int n = 0;
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' &&
           *p != '\t' && *p != '\n' && *p != '\r') {
        if (n < outsz - 1)
            out[n++] = *p;
        p++;
    }
    out[n] = 0;
    return p;
}

/* A URL or file name that does not fit is useless cut short: it would request
   a different file. Leave the field empty so the caller's fallback applies. */
static const char* jname(const char* p, char* out, int outsz)
{
    p = jval(p, out, outsz);
    if ((int)strlen(out) >= outsz - 1)
        out[0] = 0;
    return p;
}

/* JSON boolean. Both providers send it bare, but accept a quoted form
   too rather than silently treating "true" as false. */
static const char* jbool(const char* p, bool* out)
{
    char tmp[8];
    p = jval(p, tmp, sizeof(tmp));
    *out = (tmp[0] == 't' || tmp[0] == 'T' || tmp[0] == '1');
    return p;
}

/* id field: quoted on some providers, bare on others */
static const char* juint(const char* p, unsigned int* out)
{
    char tmp[24];
    p = jval(p, tmp, sizeof(tmp));
    *out = (unsigned int)strtoul(tmp, NULL, 10);
    return p;
}

/* Metadata used only by the SFW check. The JSON scanner still reads these
   fields for every provider, but the check itself is optional. */
struct PostMeta
{
    unsigned int tags;
    char rating[16];
};

enum { META_CHILD = 1, META_UNSAFE = 2 };

/* Compare a complete word without requiring a temporary lowercase copy. */
static bool word_in_list(const char* word, size_t len, const char* const* list)
{
    for (; *list; ++list) {
        const char* expected = *list;
        if (strlen(expected) != len)
            continue;
        size_t i = 0;
        while (i < len &&
               tolower((unsigned char)word[i]) == expected[i])
            ++i;
        if (i == len)
            return true;
    }
    return false;
}

static unsigned int tag_flags(const char* tag, size_t len)
{
    static const char* const child_tags[] = {
        "aged_down", "baby", "kid", "kids", "young", nullptr
    };
    static const char* const child_words[] = {
        "child", "children", "toddler", "toddlers", "infant", "preteen",
        "underage", "kindergarten", "elementary", nullptr
    };
    static const char* const unsafe_words[] = {
        "loli", "lolis", "lolicon", "shota", "shotas", "shotacon",
        "toddlercon", nullptr
    };

    unsigned int flags = word_in_list(tag, len, child_tags) ? META_CHILD : 0;
    const char* p = tag;
    const char* end = tag + len;
    while (p < end) {
        while (p < end && !isalnum((unsigned char)*p))
            ++p;
        const char* start = p;
        while (p < end && isalnum((unsigned char)*p))
            ++p;
        if (p == start)
            continue;
        size_t word_len = (size_t)(p - start);
        if (word_in_list(start, word_len, unsafe_words))
            flags |= META_UNSAFE;
        else if (word_in_list(start, word_len, child_words))
            flags |= META_CHILD;
    }
    return flags;
}

/* Walk a space-separated tag list. JSON strings may contain escaped quotes;
   query mode also ignores negated tags such as -loli. */
static unsigned int scan_tag_list(const char* p, char end, bool query)
{
    unsigned int flags = 0;
    while (*p && *p != end) {
        while (isspace((unsigned char)*p))
            ++p;
        if (!*p || *p == end)
            break;

        bool excluded = query && *p == '-';
        if (excluded)
            ++p;
        char tag[192];
        size_t n = 0;
        while (*p && *p != end && !isspace((unsigned char)*p)) {
            if (*p == '\\' && p[1] && !query)
                ++p;
            if (n < sizeof(tag) - 1)
                tag[n++] = (char)tolower((unsigned char)*p);
            ++p;
        }
        tag[n] = 0;
        if (!excluded)
            flags |= tag_flags(tag, n);
        while (isspace((unsigned char)*p))
            ++p;
    }
    return flags;
}

bool sfw_query_blocked(const char* tags)
{
    return (scan_tag_list(tags, 0, true) & META_UNSAFE) != 0;
}

/* SFW mode accepts safe-rated posts and rejects the age-related tags above.
   A missing rating is not trusted for child-related posts. As in the earlier
   parser, a post with neither a file nor a sample is omitted in this mode. */
static bool sfw_post_rejected(const Post* post, const PostMeta* meta)
{
    char rating = (char)tolower((unsigned char)meta->rating[0]);
    if (rating && rating != 's')
        return true;
    if (meta->tags & META_UNSAFE)
        return true;
    if ((meta->tags & META_CHILD) && rating != 's')
        return true;
    return !post->file[0] && !post->sample[0];
}

/* Parse the object at ob into post. Returns a pointer past its closing
   brace, or ob itself if there is no object there. */
static const char* parse_object(const char* ob, Post* post, PostMeta* meta)
{
    memset(post, 0, sizeof(*post));
    memset(meta, 0, sizeof(*meta));
    post->sample_ok = true; /* only an explicit false demotes it */
    if (*ob != '{')
        return ob;
    ob++;

    const char* p = ob;
    for (;;) {
        p = skip_ws(p);
        if (*p == '}')
            return p + 1;
        if (!*p)
            return p;
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p != '"')
            return p; /* malformed: stop before we loop forever */

        char key[48];
        p = jstr(p, key, sizeof(key));
        p = skip_ws(p);
        if (*p != ':')
            return p;
        p++; /* step over the ':' onto the value */
        p = skip_ws(p);

        if (!strcmp(key, "id")) p = juint(p, &post->id);
        else if (!strcmp(key, "sample")) p = jbool(p, &post->sample_ok);
        else if (!strcmp(key, "has_sample")) p = jbool(p, &post->sample_ok);
        else if (!strcmp(key, "directory")) p = jname(p, post->directory, sizeof(post->directory));
        else if (!strcmp(key, "image")) p = jname(p, post->image, sizeof(post->image));
        else if (!strcmp(key, "preview_url")) p = jname(p, post->preview, sizeof(post->preview));
        else if (!strcmp(key, "sample_url")) p = jname(p, post->sample, sizeof(post->sample));
        else if (!strcmp(key, "file_url")) p = jname(p, post->file, sizeof(post->file));
        /* Danbooru's names for the same three URLs */
        else if (!strcmp(key, "preview_file_url")) p = jname(p, post->preview, sizeof(post->preview));
        else if (!strcmp(key, "large_file_url")) p = jname(p, post->sample, sizeof(post->sample));
        else if (!strcmp(key, "rating")) p = jval(p, meta->rating, sizeof(meta->rating));
        else if (!strcmp(key, "tags") || !strcmp(key, "tag_string")) {
            if (*p == '"')
                meta->tags |= scan_tag_list(p + 1, '"', false);
            p = jskip(p);
        }
        else p = jskip(p);
    }
}

int parse_posts(char* json, int* received, bool sfw)
{
    const char* p = json;
    Post tmp;
    PostMeta meta;
    int seen = 0;
    Post* batch = nullptr;
    int batch_count = 0;
    int batch_capacity = 0;

    while (*p) {
        const char* ob = strchr(p, '{');
        if (!ob)
            break;

        const char* end = parse_object(ob, &tmp, &meta);
        if (end <= ob) { /* unreadable: step past this brace and retry */
            p = ob + 1;
            continue;
        }

        if (tmp.image[0] || tmp.id) {
            seen++;
            if (sfw && sfw_post_rejected(&tmp, &meta)) {
                p = end;
                continue;
            }

            if (batch_count == batch_capacity) {
                int new_capacity = batch_capacity ? batch_capacity * 2 : 16;
                if (new_capacity <= batch_count)
                    new_capacity = batch_count + 1;
                Post* grown = (Post*)realloc(
                    batch, (size_t)new_capacity * sizeof(*batch));
                if (!grown) {
                    free(batch);
                    return -1;
                }
                batch = grown;
                batch_capacity = new_capacity;
            }
            batch[batch_count++] = tmp;
            p = end; /* consumed */
        } else {
            /* No image and no id, so this is a container rather than a
               post - the API envelope the results are nested in. Keep
               looking from just inside it instead of skipping past the
               whole thing, or every post would be missed. */
            p = ob + 1;
        }
    }

    /* Commit only after the whole response has been scanned. If the global
       allocation fails, the previous list remains valid and a retry cannot
       silently append a partial batch. */
    if (batch_count > 0) {
        if (batch_count > INT_MAX - post_count ||
            !reserve_posts(post_count + batch_count)) {
            free(batch);
            return -1;
        }
        memcpy(posts + post_count, batch, (size_t)batch_count * sizeof(*batch));
        post_count += batch_count;
    }
    free(batch);
    if (received)
        *received = seen;
    return batch_count;
}
