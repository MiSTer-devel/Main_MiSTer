#include <stdint.h>
#include <string.h>
#include <strings.h>

#include "../../user_io.h"
#include "../../spi.h"
#include "../../file_io.h"
#include "pentium.h"
#include "pentium_enet.h"
#include "pentium_cdrom.h"
#include "../x86/x86_share.h"

char is_pentium_pc(void)
{
	static int type = 0;
	if (!type && (user_io_get_core_name(0)[0] || user_io_get_core_name(1)[0]))
	{
		type = (!strcasecmp(user_io_get_core_name(0), "Pentium-PC") ||
		        !strcasecmp(user_io_get_core_name(1), "Pentium-PC")) ? 1 : 2;
		if (type == 1)
		{
			sd_service = pentium_sd_service;
			core_poll = pentium_poll;
		}
	}
	return type == 1;
}

void pentium_reset(void)
{
	if (!is_pentium_pc()) return;
	x86_share_reset();
}

void pentium_poll(void)
{
	if (!is_pentium_pc()) return;
	x86_share_poll();
	pentium_enet_poll();
}

int pentium_mount_hook(int index, const char *name, fileTYPE *f, int *writable)
{
	if (!is_pentium_pc() || index != PENTIUM_CDROM_SLOT) return 1;

	int r = pentium_cdrom_mount(index, name);
	if (r == PENTIUM_CDROM_HANDLED)
	{
		*writable = 0;
		f->size = (int64_t)pentium_cdrom_size(index);
	}
	else if (r == PENTIUM_CDROM_REJECT)
	{
		FileClose(f);
		return 0;
	}
	else *writable = 0;
	return 1;
}

void pentium_unmount(int index)
{
	if (!is_pentium_pc()) return;
	pentium_cdrom_unmount(index);
}

int pentium_sd_service(int disk, fileTYPE *f, int op, uint64_t lba, int sz, int ack)
{
	(void)f;
	if (!op || !is_pentium_pc()) return 0;

	if (pentium_cdrom_active(disk) || (disk == PENTIUM_CDROM_SLOT && lba >= PENTIUM_CDROM_AUDIO_BLK))
	{
		static uint8_t buf[UIO_BUFFER_SIZE];
		if (!(op & 1) || sz > (int)sizeof(buf)) return -1;

		if (!pentium_cdrom_window(disk, lba, buf, sz))
			pentium_cdrom_fill(disk, lba, buf, sz);
		EnableIO();
		spi_w(UIO_SECTOR_RD | ack);
		spi_block_write(buf, user_io_get_width(), sz);
		DisableIO();
		return 1;
	}

	return 0;
}
