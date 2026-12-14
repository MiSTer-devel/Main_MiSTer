#ifndef NEXT_SCSI_H
#define NEXT_SCSI_H

#include <stdint.h>
#include "../../file_io.h"

#define NEXT_SCSI_UNITS 4
#define NEXT_MO_SLOT    5
#define NEXT_RESP_LEN   510

int  next_mount_hook(int index, const char *name, fileTYPE *f, int *writable);
void next_unmount(int index);
int  next_sd_service(int disk, fileTYPE *f, int op, uint64_t lba, int sz, int ack);
// Magic LBA windows (>= 0x7C000000 on slot 3) shared with rtl/next/next_scsi.sv:
//   - window_fill serves 0x7E... target responses (INQUIRY, CAPACITY, MODE SENSE 6/10,
//     READ DEFECT DATA 10, TOC, SUB-CHANNEL) and 0x7C000000 CD-DA frames.
//   - window_cmd handles 0x7D... forwarded CDBs (SYNCHRONIZE CACHE 0x35 and CD audio).
void next_scsi_window_fill(uint32_t lba, uint8_t *buf, int sz);
void next_scsi_window_cmd(uint32_t lba, const uint8_t *buf, int sz);

char is_next();

#endif
