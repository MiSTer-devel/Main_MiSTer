#ifndef NEXT_DISK_H
#define NEXT_DISK_H

#include <stdint.h>
#include "../../file_io.h"

// Run-coalescing write cache for NeXT SCSI HDD targets (SC0..SC2).
// Absorbs bursts of 512-byte SCSI writes into 64 KB contiguous runs and flushes
// on read overlap, 20 ms idle, 500 ms max age, SYNCHRONIZE CACHE, or unmount.
#define NEXT_DISK_SLOTS 3

int  next_disk_service(int disk, fileTYPE *f, int op, uint64_t lba, int sz, int ack);
void next_disk_poll(void);
void next_disk_flush(int disk);

#endif
