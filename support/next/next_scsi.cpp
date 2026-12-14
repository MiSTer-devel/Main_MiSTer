#include <stdio.h>
#include <string.h>

#include "../../user_io.h"
#include "../../spi.h"
#include "../../file_io.h"
#include "next_scsi.h"
#include "next_enet.h"
#include "next_cdrom.h"
#include "next_mo.h"

static uint64_t unit_size[NEXT_SCSI_UNITS];
static uint8_t  unit_ro[NEXT_SCSI_UNITS];

static int unit_is_cd(unsigned unit)
{
	return unit == NEXT_CDROM_SLOT;
}

static uint32_t unit_blocks(unsigned unit)
{
	if (unit >= NEXT_SCSI_UNITS) return 0;
	uint64_t b = unit_size[unit] >> 9;
	return (b > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)b;
}

// Microsoft Fixed-VHD images store raw sectors followed by a single 512-byte
// metadata footer ("conectix" magic, big-endian Disk Type == 2 at bytes 60..63).
// Strip those 512 bytes from the exposed block capacity so READ CAPACITY and
// guest disk labels cannot include or overwrite the VHD footer.
static int has_fixed_vhd_footer(fileTYPE *f)
{
	if (!f || !f->opened() || f->size < 1024 || (f->size & 511)) return 0;
	uint8_t tail[512];
	int ok = 0;
	if (FileSeek(f, f->size - 512, SEEK_SET) && FileReadAdv(f, tail, 512) == 512)
	{
		uint32_t dtype = ((uint32_t)tail[60] << 24) | ((uint32_t)tail[61] << 16) |
		                 ((uint32_t)tail[62] << 8)  | tail[63];
		if (!memcmp(tail, "conectix", 8) && dtype == 2) ok = 1;
	}
	FileSeek(f, 0, SEEK_SET);
	return ok;
}

int next_mount_hook(int index, const char *name, fileTYPE *f, int *writable)
{
	if (!is_next()) return 1;
	if (index == NEXT_CDROM_SLOT)
	{
		if (next_cdrom_mount(index, name) != NEXT_CDROM_HANDLED)
		{
			FileClose(f);
			return 0;
		}
		*writable = 0;
		f->size = (int64_t)next_cdrom_size(index);
	}
	else if (index >= 0 && index < NEXT_SCSI_UNITS && has_fixed_vhd_footer(f))
	{
		f->size -= 512;
	}
	if (index >= 0 && index < NEXT_SCSI_UNITS)
	{
		unit_size[index] = (uint64_t)f->size;
		unit_ro[index] = !*writable;
	}
	return 1;
}

void next_unmount(int index)
{
	if (!is_next()) return;
	if (index == NEXT_CDROM_SLOT) next_cdrom_unmount(index);
	if (index >= 0 && index < NEXT_SCSI_UNITS) unit_size[index] = 0;
}

static int resp_inquiry(unsigned unit, int lun_nz, uint8_t *out)
{
	int cd = unit_is_cd(unit);
	out[0] = lun_nz ? 0x7F : cd ? 0x05 : 0x00;
	out[1] = cd ? 0x80 : 0x00;
	out[2] = 0x01;
	out[3] = 0x01;
	out[4] = 0x31;
	out[7] = 0x1C;
	memcpy(out + 8, "Previous", 8);
	memcpy(out + 16, cd ? "CD-ROM          " : "HDD             ", 16);
	out[32] = cd ? '1' : 'B';
	return 54;
}

static int resp_capacity(unsigned unit, uint8_t *out)
{
	uint32_t blocks = unit_blocks(unit);
	// Guard 0-block mounts so (blocks - 1) cannot underflow to 0xFFFFFFFF.
	if (!blocks) return 0;
	uint32_t last = blocks - 1;
	out[0] = (uint8_t)(last >> 24); out[1] = (uint8_t)(last >> 16);
	out[2] = (uint8_t)(last >> 8);  out[3] = (uint8_t)last;
	out[6] = 0x02;
	return 8;
}

// NeXTSTEP's 4.3BSD UFS superblock stores cylinder count in a signed 16-bit
// field (short fs_ncyl), so cylinder counts >= 32768 wrap negative in disk(8)
// and newfs(8).  Scale heads x sectors/track across <2 GiB (4x32), <8 GiB (8x64),
// and >=8 GiB (16x128) to keep cyl < 32768, and floor-divide (blocks / spc) so
// cyl * heads * spt never exceeds the image's addressable block count.
static void geom_for_blocks(uint32_t blocks, uint32_t *cyl_out, uint8_t *heads_out, uint8_t *spt_out)
{
	uint8_t heads = 4;
	uint8_t spt   = 32;
	if (blocks >= (32768u * 512u))
	{
		heads = 16;
		spt   = 128;
	}
	else if (blocks >= (32768u * 128u))
	{
		heads = 8;
		spt   = 64;
	}
	uint32_t spc = (uint32_t)heads * spt;
	uint32_t cyl = blocks / spc;
	if (blocks > 0 && cyl == 0) cyl = 1;
	*cyl_out   = cyl & 0xFFFFFFu;
	*heads_out = heads;
	*spt_out   = spt;
}

static int page_bytes(unsigned unit, uint8_t page, uint8_t *o)
{
	uint32_t blocks = unit_blocks(unit);
	uint32_t cyl = 0;
	uint8_t heads = 4, spt = 32;
	geom_for_blocks(blocks, &cyl, &heads, &spt);
	switch (page)
	{
	case 0x00:
		o[1] = 0x02; o[2] = 0x80;
		return 4;
	case 0x01:
		o[0] = 0x01; o[1] = 0x02; o[3] = 0x1B;
		return 4;
	case 0x02: // Disconnect-Reconnect page (queried by NeXTSTEP disk/sd driver)
		o[0] = 0x02; o[1] = 0x0E; o[2] = 0x80; o[3] = 0x80;
		return 16;
	case 0x03:
		o[0] = 0x03; o[1] = 0x16; o[11] = spt; o[12] = 0x02; o[15] = 0x01;
		o[20] = unit_is_cd(unit) ? 0xA0 : 0x80;
		return 24;
	case 0x04:
		o[0] = 0x04; o[1] = 0x12;
		o[2] = (uint8_t)(cyl >> 16); o[3] = (uint8_t)(cyl >> 8); o[4] = (uint8_t)cyl;
		o[5] = heads;
		return 20;
	case 0x08: // Caching page (HDD only; WCE=1 bit 2)
		if (unit_is_cd(unit)) return 0;
		o[0] = 0x08; o[1] = 0x0A; o[2] = 0x04;
		return 12;
	case 0x0E:
		if (!unit_is_cd(unit)) return 0;
		o[0] = 0x0E; o[1] = 0x0E; o[2] = 0x04; o[6] = 75; o[7] = 75;
		memcpy(o + 8, next_cdrom_ports(), 4);
		return 16;
	case 0x2A:
		if (!unit_is_cd(unit)) return 0;
		o[0] = 0x2A; o[1] = 0x18; o[4] = 0x71; o[6] = 0x28; o[7] = 0x03; o[10] = 0x01;
		return 26;
	default:
		return 0;
	}
}

// Build MODE SENSE (6) (ten=0, 4-byte header) or MODE SENSE (10) (ten=1, 8-byte header).
static int resp_mode_sense(unsigned unit, int dbd, uint8_t cdb2, int ten, uint8_t *out)
{
	uint8_t page = cdb2 & 0x3F;
	unsigned pc = cdb2 >> 6;
	uint32_t blocks = unit_blocks(unit);
	int hdr_base = ten ? 8 : 4;
	int bd_len   = dbd ? 0 : 8;
	int len = hdr_base + bd_len;
	if (pc == 1 || pc == 3) return 0;
	if (page == 0x3F)
	{
		len += page_bytes(unit, 0x01, out + len);
		len += page_bytes(unit, 0x03, out + len);
		len += page_bytes(unit, 0x04, out + len);
		len += page_bytes(unit, 0x00, out + len);
	}
	else
	{
		int n = page_bytes(unit, page, out + len);
		if (!n) return 0;
		len += n;
	}
	uint8_t wp = (unit_ro[unit] || unit_is_cd(unit)) ? 0x80 : 0x00;
	if (ten)
	{
		int dlen = len - 2;
		out[0] = (uint8_t)(dlen >> 8);
		out[1] = (uint8_t)dlen;
		out[3] = wp;
		out[7] = (uint8_t)bd_len;
	}
	else
	{
		out[0] = (uint8_t)(len - 1);
		out[2] = wp;
		out[3] = 0x08;
	}
	if (!dbd)
	{
		uint8_t *bd = out + hdr_base;
		// SCSI-2 8-byte block descriptors have a 24-bit block count; clamp at 0xFFFFFF.
		uint32_t bd_blocks = (blocks > 0xFFFFFFu) ? 0xFFFFFFu : blocks;
		bd[1] = (uint8_t)(bd_blocks >> 16);
		bd[2] = (uint8_t)(bd_blocks >> 8);
		bd[3] = (uint8_t)bd_blocks;
		bd[6] = 0x02;
	}
	return len;
}

// READ DEFECT DATA (10) (0x37): return an empty 4-byte defect-list header
// echoing the requested defect-list format (cdb2[4:0]) for disk(8) formatting.
static int resp_defect_data(unsigned unit, uint8_t fmt, uint8_t *out)
{
	if (unit_is_cd(unit)) return 0;
	out[0] = 0x00;
	out[1] = fmt & 0x1F;
	out[2] = 0x00;
	out[3] = 0x00;
	return 4;
}

void next_scsi_window_fill(uint32_t lba, uint8_t *buf, int sz)
{
	memset(buf, 0, sz);
	if (lba == NEXT_FRAME_BLK) { next_cdrom_frame(buf, sz); return; }
	if (lba < NEXT_RESP_BLK || sz < 512) return;

	unsigned unit = (lba >> 20) & 0xF;
	unsigned fl   = (lba >> 16) & 0xF;
	unsigned op   = (lba >> 8) & 0xFF;
	uint8_t  a    = (uint8_t)lba;
	int len = 0;
	if (unit >= NEXT_SCSI_UNITS) return;

	switch (op)
	{
	case 0x12: len = resp_inquiry(unit, fl & 8, buf); break;
	case 0x25: len = resp_capacity(unit, buf); break;
	case 0x1A: len = resp_mode_sense(unit, fl & 1, a, 0, buf); break;
	case 0x5A: len = resp_mode_sense(unit, fl & 1, a, 1, buf); break;
	case 0x37: len = resp_defect_data(unit, a, buf); break;
	case 0x43:
		if (unit_is_cd(unit) && next_cdrom_toc())
			len = next_cd_resp_toc(next_cdrom_toc(), fl & 1, (fl >> 1) & 3, a, buf);
		break;
	case 0x42:
		if (unit_is_cd(unit))
		{
			next_cd_pos pos;
			next_cdrom_pos(&pos);
			len = next_cd_resp_subch(&pos, fl & 1, fl & 2, a, buf);
		}
		break;
	default: break;
	}
	buf[NEXT_RESP_LEN]     = (uint8_t)(len >> 8);
	buf[NEXT_RESP_LEN + 1] = (uint8_t)len;
}

void next_scsi_window_cmd(uint32_t lba, const uint8_t *buf, int sz)
{
	unsigned unit = (lba >> 20) & 0xF;
	uint8_t  op   = (uint8_t)(lba >> 8);
	if (op == 0x35) return;
	if (unit_is_cd(unit)) next_cdrom_command(lba, buf, sz);
}

int next_sd_service(int disk, fileTYPE *, int op, uint64_t lba, int sz, int ack)
{
	lba = (uint32_t)lba;
	static uint8_t buf[4096];
	if (!is_next() || sz > (int)sizeof(buf)) return 0;

	if (disk == NEXT_CDROM_SLOT && lba >= NEXT_WIN_BASE)
	{
		if (op == 2)
		{
			EnableIO();
			spi_w(UIO_SECTOR_WR | ack);
			spi_block_read(buf, user_io_get_width(), sz);
			DisableIO();
			next_scsi_window_cmd((uint32_t)lba, buf, sz);
		}
		else if (op & 1)
		{
			next_scsi_window_fill((uint32_t)lba, buf, sz);
			EnableIO();
			spi_w(UIO_SECTOR_RD | ack);
			spi_block_write(buf, user_io_get_width(), sz);
			DisableIO();
		}
		else return -1;
		return 1;
	}

	if (disk == NEXT_MO_SLOT && lba >= NEXT_WIN_BASE)
	{
		if (op == 2)
		{
			EnableIO();
			spi_w(UIO_SECTOR_WR | ack);
			spi_block_read(buf, user_io_get_width(), sz);
			DisableIO();
			next_mo_command(lba, buf, sz);
		}
		else if (op & 1)
		{
			next_mo_fill(lba, buf, sz);
			EnableIO();
			spi_w(UIO_SECTOR_RD | ack);
			spi_block_write(buf, user_io_get_width(), sz);
			DisableIO();
		}
		else return -1;
		return 1;
	}

	if (next_cdrom_active(disk))
	{
		if (op & 1)
		{
			next_cdrom_fill(disk, lba, buf, sz);
			EnableIO();
			spi_w(UIO_SECTOR_RD | ack);
			spi_block_write(buf, user_io_get_width(), sz);
			DisableIO();
		}
		else return -1;
		return 1;
	}

	return 0;
}

char is_next()
{
	static int type = 0;
	if (!type && user_io_get_core_name(1)[0])
	{
		type = (!strcasecmp(user_io_get_core_name(1), "NeXT") || !strcasecmp(user_io_get_core_name(1), "NeXT-Color")) ? 1 : 2;
		if (type == 1)
		{
			sd_service = next_sd_service;
			core_poll = next_enet_poll;
		}
	}
	return type == 1;
}
