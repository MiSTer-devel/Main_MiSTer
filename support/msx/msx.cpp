// MSX core: battery-backed SRAM images.
//
// The core describes up to three owners of SRAM (machine, cartridge slot A, slot B) and bumps a
// generation number whenever the machine is rebuilt. For a new generation this module mounts one
// image per owner, named by the owner, and acknowledges the generation; the core then loads the
// images and saves into them by itself (sd_rd / sd_wr as any other image).
//
//   saves/MSX/machine/<machine ID>.sav   machine (RTC memory, firmware SRAM, ...)
//   saves/MSX/rom/<CRC32>.sav            ROM cartridge with SRAM
//   saves/MSX/cart/<ID>_<A|B>.sav        cartridge chosen in the OSD (FM-PAC, ...)
//
// A missing file is created by the first write of the core (user_io_file_mount with pre = 1).
//
// Protocol (EXT_BUS of the core):
//   0x70 read:  'N','V'; gen << 8 | owners; per owner: vd << 8 | kind, sectors, CRC32 low, high,
//               16 words of the ID (two characters a word, low byte first, zero padded)
//   0x71 write: generation that is mounted
//   0x72:       hello, before the first file is loaded: the core then waits for the ack of
//               every generation before it starts the machine
//   0x73 read: SM-X DDR3 mailbox protocol v1 (0x534D)

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <inttypes.h>

#include "../../spi.h"
#include "../../user_io.h"
#include "../../file_io.h"
#include "../../hardware.h"
#include "msx.h"
#include "msx_smx.h"

#define MSX_NV_INFO 0x70
#define MSX_NV_ACK  0x71
#define MSX_NV_HELLO 0x72
#define MSX_SMX_INFO 0x73
#define NV_MAGIC    0x4E56
#define NV_OWNERS   3
#define NV_ID       32
#define NV_IMAGES   16

enum { NV_NONE = 0, NV_MACHINE = 1, NV_ROM = 2, NV_CART = 3 };

struct nv_owner
{
	uint8_t  kind;
	uint8_t  vd;
	uint16_t sectors;
	uint32_t crc;
	char     id[NV_ID + 1];
};

static uint32_t poll_timer = 0;
static int      have_gen = 0;
static uint8_t  last_gen = 0;

static int nv_read(uint8_t *gen, nv_owner *own)
{
	spi_uio_cmd_cont(MSX_NV_INFO);
	uint16_t magic = spi_w(0);
	uint16_t head  = spi_w(0);
	int ok = (magic == NV_MAGIC) && ((head & 0xFF) == NV_OWNERS);
	if (ok)
	{
		for (int o = 0; o < NV_OWNERS; o++)
		{
			uint16_t w = spi_w(0);
			own[o].kind    = w & 0xFF;
			own[o].vd      = w >> 8;
			own[o].sectors = spi_w(0);
			own[o].crc     = spi_w(0);
			own[o].crc    |= ((uint32_t)spi_w(0)) << 16;
			for (int i = 0; i < NV_ID; i += 2)
			{
				w = spi_w(0);
				own[o].id[i]     = w & 0xFF;
				own[o].id[i + 1] = w >> 8;
			}
			own[o].id[NV_ID] = 0;
		}
	}
	DisableIO();
	*gen = head >> 8;
	return ok;
}

static void nv_clean(char *s)
{
	for (; *s; s++) if ((unsigned char)*s < ' ' || *s == 0x7F || strchr("/\\:*?\"<>|", *s)) *s = '_';
}

static int nv_pack_name(char *out, int size)
{
	char cfg[64], path[1024] = {};
	snprintf(cfg, sizeof(cfg), "%s.f1", user_io_get_core_name());
	if (!FileLoadConfig(cfg, path, sizeof(path) - 1) || !path[0]) return 0;
	const char *p = strrchr(path, '/');
	snprintf(out, size, "%s", p ? p + 1 : path);
	char *e = strrchr(out, '.');
	if (e) *e = 0;
	return out[0] != 0;
}

static void nv_path(const nv_owner *own, int o, char *path, int size)
{
	static const char *dirs[] = { "", "machine", "rom", "cart" };
	char name[NV_ID + 8] = {};
	path[0] = 0;

	switch (own->kind)
	{
	case NV_MACHINE:
		if (own->id[0]) snprintf(name, sizeof(name), "%s", own->id);
		else if (!nv_pack_name(name, sizeof(name))) return;
		break;
	case NV_ROM:
		snprintf(name, sizeof(name), "%08X", own->crc);
		break;
	case NV_CART:
		if (!own->id[0]) return;
		snprintf(name, sizeof(name), "%s_%c", own->id, o == 2 ? 'B' : 'A');
		break;
	default:
		return;
	}
	nv_clean(name);

	char dir[256];
	snprintf(dir, sizeof(dir), "%s/%s", SAVE_DIR, CoreName2);
	create_path(SAVE_DIR, CoreName2);
	create_path(dir, dirs[own->kind]);
	snprintf(path, size, "%s/%s/%s.sav", dir, dirs[own->kind], name);
}

void msx_init()
{
	poll_timer = 0;
	have_gen = 0;
	spi_uio_cmd(MSX_NV_HELLO);
	spi_uio_cmd_cont(MSX_SMX_INFO);
	const uint16_t smx = spi_w(0);
	DisableIO();
	if (smx == 0x534D) msx_smx_start();
}

void msx_poll()
{
	msx_smx_poll();
	if (poll_timer && !CheckTimer(poll_timer)) return;
	poll_timer = GetTimer(100);

	uint8_t gen;
	nv_owner own[NV_OWNERS] = {};
	if (!nv_read(&gen, own)) return;
	if (have_gen && gen == last_gen) return;

	static char path[NV_OWNERS][1024];
	for (int o = 0; o < NV_OWNERS; o++)
	{
		if (own[o].vd >= NV_IMAGES) own[o].kind = NV_NONE;
		nv_path(&own[o], o, path[o], sizeof(path[o]));
		for (int p = 0; p < o; p++) if (path[o][0] && !strcmp(path[o], path[p])) path[o][0] = 0;
	}

	for (int o = 0; o < NV_OWNERS; o++)
	{
		if (own[o].vd >= NV_IMAGES)
		{
			printf("MSX SRAM: owner %d: no image %d\n", o, own[o].vd);
			continue;
		}
		if (path[o][0]) printf("MSX SRAM: owner %d (kind %d, %d sectors) -> %s, image %d\n", o, own[o].kind, own[o].sectors, path[o], own[o].vd);
		user_io_file_mount(path[o], own[o].vd, path[o][0] ? 1 : 0);
	}

	spi_uio_cmd16(MSX_NV_ACK, gen);
	have_gen = 1;
	last_gen = gen;
}

char is_msx()
{
	static int is_msx_type = 0;
	if (!is_msx_type && user_io_get_core_name(1)[0])
	{
		is_msx_type = strcasecmp(user_io_get_core_name(1), "MSX") ? 2 : 1;
		if (is_msx_type == 1) core_poll = msx_poll;
	}
	return (is_msx_type == 1);
}
