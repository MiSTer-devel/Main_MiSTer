#ifndef NUON_H
#define NUON_H

#include <stdint.h>

#define NUON_SLOT_DISC    0
#define NUON_SLOT_EEPROM  1
#define NUON_SLOT_CARD    2
#define NUON_TOC_INDEX    250

#define NUON_BIT_NEW_CARD 21

#define NUON_DISC_NONE    0
#define NUON_DISC_DVD     1
#define NUON_DISC_CD      3

struct nuon_disc_info_t
{
	int      disc_type;
	int      raw_2352;
	int      has_cdda;
	int      default_cdda;
	int      track_count;
	uint32_t sector_size;
	uint32_t total_sectors;
	uint64_t virtual_byte_size;
};

struct fileTYPE;

void nuon_init();
void nuon_mgl_premount();
void nuon_set_image(int index, const char *filename);
void nuon_new_card();
int  nuon_sd_service(int disk, fileTYPE *f, int op, uint64_t lba, int sz, int ack);
void nuon_poll();
void nuon_bitstream_poll();
void nuon_build_mpe0_dtrom(uint8_t rom[16384]);

char is_nuon();

int  nuon_disc_mount(const char *filename);
void nuon_disc_unmount();
void nuon_disc_read(uint64_t byte_offset, uint8_t *buf, uint32_t len);
int  nuon_disc_build_toc(uint8_t toc[1024]);
const nuon_disc_info_t *nuon_disc_get_info();

#endif
