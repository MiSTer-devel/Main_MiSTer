#ifndef PLAYDIA_H
#define PLAYDIA_H

#include <stdint.h>

#define PLAYDIA_SLOT_CD    0
#define PLAYDIA_SLOT_FENCE 1

void playdia_mgl_premount();
void playdia_set_image(int index, const char *filename);
struct fileTYPE;
int  playdia_sd_service(int disk, fileTYPE *f, int op, uint64_t lba, int sz, int ack);

char is_playdia();

#endif
