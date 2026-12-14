#ifndef NEXT_DISK_H
#define NEXT_DISK_H

#include <stdint.h>
#include "../../file_io.h"

#define NEXT_DISK_SLOTS 3

int  next_disk_service(int disk, fileTYPE *f, int op, uint64_t lba, int sz, int ack);
void next_disk_poll(void);
void next_disk_flush(int disk);

#endif
