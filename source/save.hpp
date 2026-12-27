// save.hpp - saving the current post, three ways.
//
//   SAVE_DEST_SD     streams the untouched original to
//                  sdmc:/switch/booruounce/<name>
//   SAVE_DEST_AVATAR streams the untouched original to
//                  sdmc:/avatars/booruounce/<name>
//   SAVE_DEST_ALBUM  streams it to a temp file, letterboxes it onto a
//                  1280x720 canvas and hands it to the system album
//                  via caps:su, with the source URL embedded in the
//                  album entry's user data.
//
// "saved!" / "save failed" are a 3s toast, not a sticky state.

#pragma once

#include <cstdint>

typedef enum { SAVE_IDLE, SAVE_ACTIVE, SAVE_OK, SAVE_ERR } SaveState;
typedef enum { SAVE_DEST_SD, SAVE_DEST_AVATAR, SAVE_DEST_ALBUM } SaveDest;

void save_init(void);
void save_exit(void);
void save_reset(void);
void save_request(int post, SaveDest dest);
void save_pump(void); /* call every frame */

SaveState save_state(void);
uint32_t save_bytes(void);
bool save_take_album_notice(void); /* consumed on first album success */
const char* save_error(void);      /* why the last save failed, "" if none */
bool save_status_live(void);       /* true for 3s after a save finishes */