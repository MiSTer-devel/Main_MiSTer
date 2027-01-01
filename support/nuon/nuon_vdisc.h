#ifndef NUON_VDISC_H
#define NUON_VDISC_H

#include <stdint.h>

int      nuon_vdisc_mount_cd(const char *filename);
int      nuon_vdisc_mount_cof(const char *filename);
void     nuon_vdisc_unmount();
int      nuon_vdisc_active();
int      nuon_vdisc_is_dvd();
uint32_t nuon_vdisc_sectors();
void     nuon_vdisc_read_sector(uint32_t lba, uint8_t out[2048]);

#endif
