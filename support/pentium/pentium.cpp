#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "../../user_io.h"
#include "../../menu.h"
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

static int pentium_mgl = 0;

void pentium_set_mgl(int active)
{
	pentium_mgl = active ? 1 : 0;
}

int pentium_is_mgl(void)
{
	return is_pentium_pc() && pentium_mgl;
}

void pentium_reset(void)
{
	if (!is_pentium_pc()) return;
	x86_share_reset();
}

void pentium_reset_settings(void)
{
	if (!is_pentium_pc()) return;

	char str[64];
	for (int i = 0; i < 6; i++)
	{
		snprintf(str, sizeof(str), "%s.s%d", user_io_get_core_name(), i);
		FileDeleteConfig(str);
		if (strcmp(user_io_get_core_name(0), user_io_get_core_name(1)))
		{
			snprintf(str, sizeof(str), "%s.s%d", user_io_get_core_name(1), i);
			FileDeleteConfig(str);
		}
		StoreIdx_S(i, "");
		user_io_file_mount("", i);
	}
}

void pentium_poll(void)
{
	if (!is_pentium_pc()) return;
	x86_share_poll();
	pentium_enet_poll();
}

static int pentium_vhd_footer_type(fileTYPE *f)
{
	if (!f || !f->opened() || f->size < 1024) return 0;

	uint8_t buf[512];
	int vhd_type = 0;

	// Check EOF 512-byte Connectix/Microsoft VHD footer first (Fixed/Dynamic/Differencing)
	if (!(f->size & 511) && FileSeek(f, f->size - 512, SEEK_SET) && FileReadAdv(f, buf, 512) == 512)
	{
		uint32_t dtype = ((uint32_t)buf[60] << 24) | ((uint32_t)buf[61] << 16) |
		                 ((uint32_t)buf[62] << 8)  | buf[63];
		if (!memcmp(buf, "conectix", 8) && (dtype >= 2 && dtype <= 4))
			vhd_type = (int)dtype;
	}

	// Dynamic/Differencing VHDs also store a copy of the 512-byte footer at offset 0
	if (!vhd_type && FileSeek(f, 0, SEEK_SET) && FileReadAdv(f, buf, 512) == 512)
	{
		uint32_t dtype = ((uint32_t)buf[60] << 24) | ((uint32_t)buf[61] << 16) |
		                 ((uint32_t)buf[62] << 8)  | buf[63];
		if (!memcmp(buf, "conectix", 8) && (dtype == 3 || dtype == 4))
			vhd_type = (int)dtype;
	}

	FileSeek(f, 0, SEEK_SET);
	return vhd_type;
}

int pentium_mount_hook(int index, const char *name, fileTYPE *f, int *writable)
{
	if (!is_pentium_pc()) return 1;

	if (index == PENTIUM_CDROM_SLOT)
	{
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

	// IDE HDD slots (2 = IDE 0-0, 3 = IDE 0-1, 5 = IDE 1-1): hide Fixed-VHD 512B
	// metadata footer from the guest and reject unsupported Dynamic/Differencing VHDs.
	if (index == 2 || index == 3 || index == 5)
	{
		int vhd_type = pentium_vhd_footer_type(f);
		if (vhd_type == 2)
		{
			f->size -= 512;
		}
		else if (vhd_type == 3 || vhd_type == 4)
		{
			Info("Dynamic VHD unsupported!\nConvert to Fixed VHD.", 4000);
			FileClose(f);
			return 0;
		}
	}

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
