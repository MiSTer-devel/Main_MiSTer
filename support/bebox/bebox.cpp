#include <stdint.h>
#include <string.h>
#include <strings.h>

#include "../../user_io.h"
#include "../../spi.h"
#include "../../file_io.h"
#include "../mac/mac_cdrom.h"
#include "bebox.h"
#include "bebox_enet.h"

char is_bebox(void)
{
	static int type = 0;
	if (!type && (user_io_get_core_name(0)[0] || user_io_get_core_name(1)[0]))
	{
		type = (!strcasecmp(user_io_get_core_name(0), "BeBox") ||
		        !strcasecmp(user_io_get_core_name(1), "BeBox")) ? 1 : 2;
		if (type == 1)
		{
			sd_service = bebox_sd_service;
			core_poll = bebox_poll;
		}
	}
	return type == 1;
}

void bebox_poll(void)
{
	if (!is_bebox()) return;
	bebox_enet_poll();
}

int bebox_sd_service(int disk, fileTYPE *f, int op, uint64_t lba, int sz, int ack)
{
	(void)f;
	if (!op || !is_bebox()) return 0;

	lba = (uint32_t)lba;
	if (mac_cdrom_active(disk) || (disk == BEBOX_CDROM_SLOT && lba >= MAC_CDROM_AUDIO_BLK))
	{
		static uint8_t buf[4096];
		if (!(op & 1) || sz > (int)sizeof(buf)) return -1;

		mac_cdrom_fill(disk, lba, buf, sz);
		EnableIO();
		spi_w(UIO_SECTOR_RD | ack);
		spi_block_write(buf, user_io_get_width(), sz);
		DisableIO();
		return 1;
	}

	return 0;
}
