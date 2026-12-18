#ifndef BEBOX_H
#define BEBOX_H

#include <stdint.h>
#include "../../file_io.h"

#define BEBOX_CDROM_SLOT 1

char is_bebox(void);
void bebox_poll(void);
int  bebox_sd_service(int disk, fileTYPE *f, int op, uint64_t lba, int sz, int ack);

#endif
