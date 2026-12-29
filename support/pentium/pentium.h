#ifndef PENTIUM_H
#define PENTIUM_H

#include <stdint.h>
#include "../../file_io.h"

char is_pentium_pc(void);
void pentium_set_mgl(int active);
int pentium_is_mgl(void);
void pentium_reset(void);
void pentium_reset_settings(void);
void pentium_poll(void);

int pentium_mount_hook(int index, const char *name, fileTYPE *f, int *writable);
void pentium_unmount(int index);
int pentium_sd_service(int disk, fileTYPE *f, int op, uint64_t lba, int sz, int ack);

#endif
