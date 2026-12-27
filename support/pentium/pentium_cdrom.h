// Pentium-PC ATAPI CD-ROM slot: CUE/BIN, CHD, raw-sector translation, and TOC/CD-DA windows.

#ifndef PENTIUM_CDROM_H
#define PENTIUM_CDROM_H

#include <stdint.h>

#define PENTIUM_CDROM_SLOT      4
#define PENTIUM_CDROM_AUDIO_BLK 0x80000000ULL
#define PENTIUM_CDROM_TOC_BLK   0xC0000000ULL

enum
{
	PENTIUM_CDROM_PASSTHRU = 0,
	PENTIUM_CDROM_HANDLED  = 1,
	PENTIUM_CDROM_REJECT   = 2,
};

int pentium_cdrom_mount(int index, const char *name);
uint64_t pentium_cdrom_size(int index);
int pentium_cdrom_active(int index);

void pentium_cdrom_fill(int index, uint64_t lba, uint8_t *buf, int sz);
void pentium_cdrom_unmount(int index);

int pentium_cdrom_window(int index, uint64_t lba, uint8_t *buf, int sz);

#endif
