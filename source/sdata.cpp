// sdata.cpp - key=value settings file on the SD card.

#include "sdata.hpp"
#include "net.hpp" // PV_COUNT for the provider clamp

#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <sys/stat.h>

#define SDATA_PATH "sdmc:/switch/booruounce/save.dat"
#define SDATA_TAGS 128

static struct
{
    int provider;
    bool adult;
    bool albumwarn;
    int hist_n;
    char hist[SDATA_HIST_MAX][SDATA_TAGS];
} s;

static bool s_dirty;

void sdata_load(void)
{
    memset(&s, 0, sizeof(s));

    FILE* f = fopen(SDATA_PATH, "r");
    if (!f)
        return;

    char line[SDATA_TAGS + 16];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "provider=", 9)) {
            s.provider = atoi(line + 9);
        } else if (!strncmp(line, "adult=", 6)) {
            s.adult = atoi(line + 6) == 1;
        } else if (!strncmp(line, "albumwarn=", 10)) {
            s.albumwarn = atoi(line + 10) != 0;
        } else if (!strncmp(line, "hist=", 5) && s.hist_n < SDATA_HIST_MAX) {
            /* skip blank entries: an empty row is not a search */
            if (!line[5])
                continue;
            size_t vl = strlen(line + 5);
            if (vl > SDATA_TAGS - 1)
                vl = SDATA_TAGS - 1;
            memcpy(s.hist[s.hist_n], line + 5, vl);
            s.hist[s.hist_n][vl] = 0;
            s.hist_n++;
        }
    }
    fclose(f);

    /* clamp to a valid provider index (crash-proof against corrupt saves) */
    if (s.provider < 0 || s.provider >= PV_COUNT)
        s.provider = 0;
    if (g_providers[s.provider].adult && !s.adult)
        s.provider = 0;
}

void sdata_pump(void)
{
    if (!s_dirty)
        return;
    s_dirty = false;

    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/booruounce", 0777);

    FILE* f = fopen(SDATA_PATH, "w");
    if (!f)
        return; /* no SD: settings are best-effort, do not spin on it */
    fprintf(f, "provider=%d\n", s.provider);
    fprintf(f, "adult=%d\n", s.adult ? 1 : 0);
    fprintf(f, "albumwarn=%d\n", s.albumwarn ? 1 : 0);
    for (int i = 0; i < s.hist_n; i++)
        fprintf(f, "hist=%s\n", s.hist[i]);
    fclose(f);
}

void sdata_exit(void)
{
    sdata_pump();
}

bool sdata_album_warn(void)
{
    return s.albumwarn;
}

void sdata_set_album_warn(void)
{
    if (s.albumwarn)
        return;
    s.albumwarn = true;
    s_dirty = true;
}

int sdata_provider(void)
{
    return s.provider;
}

void sdata_set_provider(int pv)
{
    if (pv == s.provider)
        return;
    s.provider = pv;
    s_dirty = true;
}

bool sdata_adult(void)
{
    return s.adult;
}

void sdata_set_adult(bool on)
{
    if (on == s.adult)
        return;
    s.adult = on;
    s_dirty = true;
}

int sdata_hist_count(void)
{
    return s.hist_n;
}

const char* sdata_hist_get(int i)
{
    if (i < 0 || i >= s.hist_n)
        return nullptr;
    return s.hist[i];
}

void sdata_hist_push(const char* tags)
{
    if (!tags || !tags[0])
        return;

    /* move existing duplicate to front */
    int found = -1;
    for (int i = 0; i < s.hist_n; i++) {
        if (!strcmp(s.hist[i], tags)) {
            found = i;
            break;
        }
    }
    if (found >= 0) {
        for (int i = found; i > 0; i--)
            memcpy(s.hist[i], s.hist[i - 1], sizeof(s.hist[0]));
        memset(s.hist[0], 0, sizeof(s.hist[0]));
        strncpy(s.hist[0], tags, SDATA_TAGS - 1);
        s.hist[0][SDATA_TAGS - 1] = 0;
        s_dirty = true;
        return;
    }

    /* shift down, cap at SDATA_HIST_MAX */
    if (s.hist_n < SDATA_HIST_MAX)
        s.hist_n++;
    for (int i = s.hist_n - 1; i > 0; i--)
        memcpy(s.hist[i], s.hist[i - 1], sizeof(s.hist[0]));
    memset(s.hist[0], 0, sizeof(s.hist[0]));
    strncpy(s.hist[0], tags, SDATA_TAGS - 1);

    s_dirty = true;
}