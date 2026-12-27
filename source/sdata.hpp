// sdata.hpp - persistent settings: provider choice, the 18+ setting,
// search history, and the first-album-save notice flag.
//
// Setters only mark the file dirty; sdata_pump() - called once per frame -
// does the actual SD write so the input handler never stalls on I/O.

#pragma once

#define SDATA_HIST_MAX 8

void sdata_load(void);
void sdata_pump(void);
void sdata_exit(void); /* flush pending changes */

int sdata_provider(void);
void sdata_set_provider(int pv);

/* are the adult sites offered? off unless the user turned it on */
bool sdata_adult(void);
void sdata_set_adult(bool on);

/* most recent first */
int sdata_hist_count(void);
const char* sdata_hist_get(int i);
void sdata_hist_push(const char* tags);

/* first album-save warning shown? */
bool sdata_album_warn(void);
void sdata_set_album_warn(void);