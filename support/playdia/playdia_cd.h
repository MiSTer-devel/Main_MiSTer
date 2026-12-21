#ifndef PLAYDIA_CD_H
#define PLAYDIA_CD_H

#include <stdint.h>

#define PLAYDIA_CD_SECTOR 2352

// Sector results; the values are the PDS1 status byte.
#define PLAYDIA_CD_MISS      -1  // still being read
#define PLAYDIA_CD_RAW        0
#define PLAYDIA_CD_PREGAP     1  // gaps not stored in the image have no bytes
#define PLAYDIA_CD_POSTGAP    2
#define PLAYDIA_CD_UNMAPPED   3
#define PLAYDIA_CD_TRUNCATED  4
#define PLAYDIA_CD_IO_ERROR   5

#define PLAYDIA_CD_AUDIO 0
#define PLAYDIA_CD_MODE1 1
#define PLAYDIA_CD_MODE2 2

// LBA 0 is the first track's INDEX 01; its pregap starts below 0. end is exclusive.
struct playdia_cd_track
{
	int number, mode;
	int first, index01, end;
};

// Opens a CUE or CHD and starts reading it ahead on its own thread. On failure the
// mounted disc stays. Do not rewrite a mounted image in place; replace it by rename.
int  playdia_cd_load(const char *filename);
void playdia_cd_unload();
// The mounted disc's track count (0 with none) and, if tracks is given, its tracks.
int  playdia_cd_tracks(const playdia_cd_track **tracks);
// Copies a sector already read and moves the read-ahead to lba. Never waits on file
// I/O: PLAYDIA_CD_MISS until lba is in. A failure is returned once, then read again
// only when asked for again.
int  playdia_cd_take(int lba, uint8_t *sector);

#endif
