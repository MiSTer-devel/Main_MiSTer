#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <atomic>
#include <string>
#include <vector>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "../../file_io.h"
#include "../../user_io.h"
#include "../../spi.h"
#include "../../hardware.h"
#include "../../menu.h"
#include "../../offload.h"
#include "../arcade/mra_loader.h"
#include "nuon.h"

namespace {

static const uint32_t NUON_NIC11_SIZE  = 2U * 1024U * 1024U; // 2 MB AT49BV1614 Flash
static const uint32_t NUON_DTROM_SIZE  = 16384U;             // 16 KB Aries 2 MPE0 Data ROM
static const uint32_t NUON_EEPROM_SAV  = 512U;               // 1 SD block (first 256 B = KS24C021 NIC5)
static const uint32_t NUON_CARD_SAV    = 128U * 1024U;       // Memory card, 256 sectors

static char g_notice[512];

// Factory Samsung DVD-N501 NTSC US 256-byte KS24C021 EEPROM (dvd-n501_xaa_ver1.2.nic5)
static const uint8_t k_default_n501_nic5[256] = {
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xB7, 0x57, 0x00, 0x00, 0x0C, 0x8C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x84, 0x00, 0x0F, 0x30, 0x00,
	0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x65, 0x6E, 0x00, 0x00, 0x55, 0x53, 0x00, 0x0F, 0x00, 0x02, 0x48, 0x00, 0x65, 0x6E, 0x00, 0x00,
	0x65, 0x6E, 0x00, 0x00, 0x39, 0x39, 0x39, 0x39, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04,
	0x00, 0x03, 0x00, 0x02, 0x00, 0x01, 0x00, 0x04, 0x00, 0x06, 0x00, 0x05, 0x00, 0x05, 0x00, 0x02,
	0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x06, 0x05, 0x01, 0x00, 0x00, 0x04, 0x01,
	0x00, 0x03, 0x60, 0x70, 0x03, 0x34, 0x8B, 0xE9, 0x04, 0x01, 0x41, 0x01, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};

static uint64_t get_existing_file_size(const char *path)
{
	if (!path || !path[0]) return 0;
	fileTYPE f;
	if (!FileOpen(&f, path, 1)) return 0;
	uint64_t sz = (f.size > 0) ? (uint64_t)f.size : 0ULL;
	FileClose(&f);
	return sz;
}

static bool has_nuon_disc_ext(const char *path)
{
	if (!path) return false;
	const char *dot = strrchr(path, '.');
	if (!dot) return false;
	return !strcasecmp(dot, ".iso") ||
	       !strcasecmp(dot, ".img") ||
	       !strcasecmp(dot, ".chd") ||
	       !strcasecmp(dot, ".cue") ||
	       !strcasecmp(dot, ".cof") ||
	       !strcasecmp(dot, ".cd");
}

static bool find_in_bios_dirs(const char *fname, char *out, size_t out_sz, uint64_t *size_out = nullptr)
{
	const char *home = HomeDir();
	char dirs[4][1024];
	snprintf(dirs[0], sizeof(dirs[0]), "%s", home);
	snprintf(dirs[1], sizeof(dirs[1]), "%s/5 BIOS", home);
	snprintf(dirs[2], sizeof(dirs[2]), "games/NUON");
	snprintf(dirs[3], sizeof(dirs[3]), "games/NUON/5 BIOS");

	for (int d = 0; d < 4; d++)
	{
		snprintf(out, out_sz, "%s/%s", dirs[d], fname);
		uint64_t sz = get_existing_file_size(out);
		if (sz > 0)
		{
			if (size_out) *size_out = sz;
			return true;
		}

		// Case-insensitive directory fallback on Linux filesystems
		DIR *dirp = opendir(getFullPath(dirs[d]));
		if (!dirp) continue;
		bool matched = false;
		while (struct dirent *de = readdir(dirp))
		{
			if (!strcasecmp(de->d_name, fname))
			{
				snprintf(out, out_sz, "%s/%s", dirs[d], de->d_name);
				uint64_t dsz = get_existing_file_size(out);
				if (dsz > 0)
				{
					if (size_out) *size_out = dsz;
					matched = true;
					break;
				}
			}
		}
		closedir(dirp);
		if (matched) return true;
	}

	out[0] = 0;
	return false;
}

static bool find_ext_in_bios_dirs(const char *dot_ext, uint64_t min_sz, uint64_t max_sz, char *out, size_t out_sz, uint64_t *size_out = nullptr)
{
	const char *home = HomeDir();
	char dirs[4][1024];
	snprintf(dirs[0], sizeof(dirs[0]), "%s/5 BIOS", home);
	snprintf(dirs[1], sizeof(dirs[1]), "%s", home);
	snprintf(dirs[2], sizeof(dirs[2]), "games/NUON/5 BIOS");
	snprintf(dirs[3], sizeof(dirs[3]), "games/NUON");
	size_t ext_len = strlen(dot_ext);

	for (int d = 0; d < 4; d++)
	{
		DIR *dirp = opendir(getFullPath(dirs[d]));
		if (!dirp) continue;
		bool matched = false;
		while (struct dirent *de = readdir(dirp))
		{
			if (de->d_name[0] == '.') continue;
			size_t nlen = strlen(de->d_name);
			if (nlen <= ext_len || strcasecmp(de->d_name + nlen - ext_len, dot_ext) != 0)
				continue;
			snprintf(out, out_sz, "%s/%s", dirs[d], de->d_name);
			uint64_t sz = get_existing_file_size(out);
			if (sz >= min_sz && (!max_sz || sz <= max_sz))
			{
				if (size_out) *size_out = sz;
				matched = true;
				break;
			}
		}
		closedir(dirp);
		if (matched) return true;
	}

	out[0] = 0;
	return false;
}

// Detect whether user_io_init already loaded boot0.rom / boot.rom / NUON.ROM on index 0
static uint64_t detect_preloaded_boot_rom_size()
{
	const char *home = HomeDir();
	char cand[1024];

	snprintf(cand, sizeof(cand), "%s/boot0.rom", home);
	uint64_t sz = get_existing_file_size(cand);
	if (sz > 0) return sz;

	snprintf(cand, sizeof(cand), "%s/boot.rom", home);
	sz = get_existing_file_size(cand);
	if (sz > 0) return sz;

	char rom_name[256];
	snprintf(rom_name, sizeof(rom_name), "%s.ROM", CoreName);
	if (get_rbf_dir()[0])
	{
		snprintf(cand, sizeof(cand), "%s/%s", get_rbf_dir(), rom_name);
		sz = get_existing_file_size(cand);
		if (sz > 0) return sz;
	}

	sz = get_existing_file_size(rom_name);
	if (sz > 0) return sz;

	snprintf(cand, sizeof(cand), "bootrom/%s", rom_name);
	sz = get_existing_file_size(cand);
	if (sz > 0) return sz;

	return 0;
}

// Transmit Flash BIOS to index 1, padding < 2 MB files with 0xFF up to 0x200000 so
// nuon_rom_loader.sv always reaches nic11_ofs == 21'h1F_FFFF and asserts nic11_loaded_o.
static int tx_flash_bios_index1(const char *path)
{
	fileTYPE f;
	if (!FileOpen(&f, path)) return 0;

	uint32_t fsz = (f.size > (int64_t)NUON_NIC11_SIZE) ? NUON_NIC11_SIZE : (uint32_t)f.size;
	if (!fsz)
	{
		FileClose(&f);
		return 0;
	}

	printf("NUON: loading Flash BIOS %s (%u bytes -> 2 MB slot index 1)\n", path, (unsigned)fsz);
	user_io_set_index(1);
	user_io_set_download(1);

	static uint8_t buf[4096];
	uint32_t rem = fsz;
	while (rem > 0)
	{
		uint32_t chunk = (rem > sizeof(buf)) ? (uint32_t)sizeof(buf) : rem;
		if (FileReadAdv(&f, buf, (int)chunk) != (int)chunk) break;
		user_io_file_tx_data(buf, chunk);
		rem -= chunk;
	}
	FileClose(&f);

	uint32_t sent = fsz - rem;
	if (sent < NUON_NIC11_SIZE)
	{
		memset(buf, 0xFF, sizeof(buf));
		uint32_t pad = NUON_NIC11_SIZE - sent;
		while (pad > 0)
		{
			uint32_t chunk = (pad > sizeof(buf)) ? (uint32_t)sizeof(buf) : pad;
			user_io_file_tx_data(buf, chunk);
			pad -= chunk;
		}
	}

	user_io_set_download(0);
	StoreIdx_F(1, path);
	return 1;
}

static void seed_and_mount_eeprom()
{
	char save_dir[1024];
	char eeprom_path[1024];
	snprintf(save_dir, sizeof(save_dir), "%s/%s", SAVE_DIR, CoreName2);
	FileCreatePath(save_dir);
	snprintf(eeprom_path, sizeof(eeprom_path), "%s/eeprom.sav", save_dir);

	uint64_t existing_sz = get_existing_file_size(eeprom_path);
	if (existing_sz == 0)
	{
		uint8_t buf[NUON_EEPROM_SAV];
		memset(buf, 0xFF, sizeof(buf));
		memcpy(buf, k_default_n501_nic5, sizeof(k_default_n501_nic5));

		char nic5_path[1024];
		if (find_in_bios_dirs("dvd-n501_xaa_ver1.2.nic5", nic5_path, sizeof(nic5_path)) ||
		    find_ext_in_bios_dirs(".nic5", 256, 4096, nic5_path, sizeof(nic5_path)))
		{
			fileTYPE nf;
			if (FileOpen(&nf, nic5_path, 1))
			{
				if (FileReadAdv(&nf, buf, 256) == 256)
					printf("NUON: seeded %s from %s\n", eeprom_path, nic5_path);
				FileClose(&nf);
			}
		}
		else
		{
			printf("NUON: seeded %s with default N501 NTSC US EEPROM\n", eeprom_path);
		}

		FileSave(eeprom_path, buf, sizeof(buf));
	}
	else if (existing_sz < NUON_EEPROM_SAV)
	{
		uint8_t buf[NUON_EEPROM_SAV];
		memset(buf, 0xFF, sizeof(buf));
		fileTYPE ef;
		if (FileOpen(&ef, eeprom_path, 1))
		{
			FileReadAdv(&ef, buf, (int)existing_sz);
			FileClose(&ef);
			FileSave(eeprom_path, buf, sizeof(buf));
		}
	}

	user_io_set_index(NUON_SLOT_EEPROM);
	user_io_file_mount(eeprom_path, NUON_SLOT_EEPROM, 1, NUON_EEPROM_SAV);
	StoreIdx_S(NUON_SLOT_EEPROM, eeprom_path);
}

static void nuon_send_toc()
{
	uint8_t toc[1024];
	nuon_disc_build_toc(toc);
	user_io_set_index(NUON_TOC_INDEX);
	user_io_set_download(1);
	user_io_file_tx_data(toc, sizeof(toc));
	user_io_set_download(0);
}

} // namespace

// The player keeps changed settings in memory until the tray opens. So once it
// has started, its tray button is pressed before another disc goes in, and it
// gets a second to store them. The core notes no change while the menu is open.
enum { DISC_IN, DISC_WAITS_FOR_MENU, DISC_WAITS_FOR_TRAY };
static char          disc_next[1024];
static int           disc_state = DISC_IN;
static unsigned long disc_at;
static unsigned long started_at;
static bool          card_in;

// One memory card for all games patched to save. It is made here, as their BIOS
// functions can't make a file longer. A card picked in the menu is in already.
static void mount_card()
{
	if (card_in) return;
	char path[1024];
	snprintf(path, sizeof(path), "%s/%s/card.sav", SAVE_DIR, CoreName2);
	if (get_existing_file_size(path) < NUON_CARD_SAV)
	{
		static uint8_t blank[NUON_CARD_SAV];
		memset(blank, 0, sizeof(blank));
		fileTYPE f;
		if (FileOpen(&f, path, 1))
		{
			FileReadAdv(&f, blank, sizeof(blank));
			FileClose(&f);
		}
		FileSave(path, blank, sizeof(blank));
	}
	nuon_set_image(NUON_SLOT_CARD, path);
	StoreIdx_S(NUON_SLOT_CARD, path);
}

// "New Memory Card": card2.sav, card3.sav, ... It is kept like a card picked in the menu
void nuon_new_card()
{
	static char path[1024];
	memset(path, 0, sizeof(path));
	int n = 2;
	do snprintf(path, sizeof(path), "%s/%s/card%d.sav", SAVE_DIR, CoreName2, n++);
	while (FileExists(path));

	static uint8_t blank[NUON_CARD_SAV];
	if (!FileSave(path, blank, sizeof(blank)))
	{
		snprintf(g_notice, sizeof(g_notice), "Memory card not created");
		return;
	}
	nuon_set_image(NUON_SLOT_CARD, path);
	StoreIdx_S(NUON_SLOT_CARD, path);

	char config[64];
	snprintf(config, sizeof(config), "%s.s%d", user_io_get_core_name(), NUON_SLOT_CARD);
	FileSaveConfig(config, path, sizeof(path));
	snprintf(g_notice, sizeof(g_notice), "New memory card:\n%s", path);
}

static void load_firmware()
{
	uint64_t boot_rom_sz = detect_preloaded_boot_rom_size();
	bool bios_loaded = (boot_rom_sz > 0);
	char found_path[1024];
	uint64_t found_sz = 0;

	if (!bios_loaded)
	{
		if (find_in_bios_dirs("boot.rom", found_path, sizeof(found_path), &found_sz))
		{
			if (found_sz > NUON_NIC11_SIZE)
			{
				if (user_io_file_tx(found_path, 0))
				{
					boot_rom_sz = found_sz;
					bios_loaded = true;
				}
			}
			else if (tx_flash_bios_index1(found_path))
			{
				boot_rom_sz = found_sz;
				bios_loaded = true;
			}
		}

		static const char *const k_bios_names[] = {
			"dvd-n501_xaa_update.nic11",
			"dvd-n501_xaa_ver1.2.nic11",
			"bios.bin"
		};
		for (size_t i = 0; !bios_loaded && i < sizeof(k_bios_names) / sizeof(k_bios_names[0]); i++)
		{
			if (find_in_bios_dirs(k_bios_names[i], found_path, sizeof(found_path)) &&
			    tx_flash_bios_index1(found_path))
			{
				bios_loaded = true;
			}
		}

		if (!bios_loaded &&
		    find_ext_in_bios_dirs(".nic11", 512U * 1024U, NUON_NIC11_SIZE, found_path, sizeof(found_path)) &&
		    tx_flash_bios_index1(found_path))
		{
			bios_loaded = true;
		}
	}

	if (!bios_loaded)
	{
		snprintf(g_notice, sizeof(g_notice), "NUON Flash BIOS (.nic11 / boot.rom)\nnot found in games/NUON/");
	}

	// MPE 0 Data ROM (16,384 B -> ioctl index 2)
	if (find_in_bios_dirs("mpe0_dtrom.bin", found_path, sizeof(found_path), &found_sz) && found_sz >= NUON_DTROM_SIZE)
	{
		printf("NUON: loading MPE0 Data ROM %s -> index 2\n", found_path);
		user_io_file_tx(found_path, 2);
		StoreIdx_F(2, found_path);
	}
	else if (boot_rom_sz <= NUON_NIC11_SIZE)
	{
		static uint8_t synth_dtrom[NUON_DTROM_SIZE];
		nuon_build_mpe0_dtrom(synth_dtrom);
		printf("NUON: synthesized 16 KB Aries 2 MPE0 Data ROM -> index 2\n");
		user_io_set_index(2);
		user_io_set_download(1);
		user_io_file_tx_data(synth_dtrom, sizeof(synth_dtrom));
		user_io_set_download(0);
	}

	// Optional MPE 0 Boot ROM override (128 B -> ioctl index 3; NUON.sv preloads reset stub)
	if (find_in_bios_dirs("mpe0_irom.bin", found_path, sizeof(found_path), &found_sz) && found_sz >= 128U)
	{
		printf("NUON: loading MPE0 Boot ROM %s -> index 3\n", found_path);
		user_io_file_tx(found_path, 3);
		StoreIdx_F(3, found_path);
	}
}

void nuon_init()
{
	load_firmware();
	seed_and_mount_eeprom();
	mount_card();
	started_at = GetTimer(5000);
}

void nuon_mgl_premount()
{
	mgl_struct *mgl = mgl_get();
	int kept = 0;
	for (int i = 0; i < mgl->count; i++)
	{
		mgl_item_struct *it = &mgl->item[i];
		bool is_s_disc = (it->type == 'S' || it->type == 's') && it->index == NUON_SLOT_DISC;
		bool is_f_disc = (it->type == 'F' || it->type == 'f') && has_nuon_disc_ext(it->path);
		if (it->action == MGL_ACTION_LOAD && (is_s_disc || is_f_disc))
		{
			char path[1024];
			if (it->path[0] == '/') snprintf(path, sizeof(path), "%s", it->path);
			else snprintf(path, sizeof(path), "%s/%s", HomeDir(), it->path);
			printf("NUON: MGL disc mounted before reset: %s\n", path);
			nuon_set_image(NUON_SLOT_DISC, path);
			StoreIdx_S(NUON_SLOT_DISC, path);
			user_io_store_filename(path);
			continue;
		}
		if (kept != i) mgl->item[kept] = *it;
		kept++;
	}
	mgl->count = kept;
}

// The disc is read by nuon_sd_service, so no file is opened in its slot. The core wants the TOC first.
static void mount_disc(const char *path)
{
	uint64_t size = 0;
	fileTYPE *image = get_image(NUON_SLOT_DISC);
	FileClose(image);
	if (nuon_disc_mount(path))
	{
		size = nuon_disc_get_info()->virtual_byte_size;
		nuon_send_toc();
		const char *name = strrchr(path, '/');
		snprintf(image->name, sizeof(image->name), "%s", name ? name + 1 : path); // shown in the menu
	}
	image->size = size;
	spi_uio_cmd_cont(UIO_SET_SDINFO);
	spi32_w((uint32_t)size);
	spi32_w((uint32_t)(size >> 32));
	DisableIO();
	spi_uio_cmd8(UIO_SET_SDSTAT, (1 << NUON_SLOT_DISC) | 0x80);
}

static void mount_image(int index, const char *path)
{
	// A new disc starts the player afresh, with the disc already in
	bool restart = (index == NUON_SLOT_DISC) && path[0] && !user_io_status_get("[0]");
	if (restart) user_io_status_set("[0]", 1);
	if (index == NUON_SLOT_DISC) mount_disc(path);
	else
	{
		user_io_set_index((unsigned char)index);
		user_io_file_mount(path, (unsigned char)index);
	}
	if (restart) user_io_status_set("[0]", 0);
}

// The memory card. The player gives up on a card that takes more than a moment to answer, and one sector written to the
// SD card takes a third of a second. So the card is kept here, and what changes goes to its file in the background.
static struct
{
	uint8_t data[NUON_CARD_SAV];
	bool changed[NUON_CARD_SAV / 512];
	bool in, waiting;
	char path[1024];
	unsigned long write_at;
} card;
static std::atomic<int> card_writes;                         // handed over, not yet on the SD card

static void card_write_back()
{
	if (!card.waiting) return;
	card.waiting = false;

	struct sector_t { uint32_t at; uint8_t data[512]; };
	std::vector<sector_t> sectors;
	for (uint32_t i = 0; i < NUON_CARD_SAV / 512; i++)
	{
		if (!card.changed[i]) continue;
		card.changed[i] = false;
		sector_t s;
		s.at = i * 512;
		memcpy(s.data, card.data + s.at, 512);
		sectors.push_back(s);
	}

	std::string path = getFullPath(card.path);
	card_writes++;
	offload_add_work([path, sectors]
	{
		int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
		if (fd < 0) printf("NUON: can't write memory card %s\n", path.c_str());
		else
		{
			for (const sector_t &s : sectors)
			{
				if (pwrite(fd, s.data, 512, s.at) != 512) printf("NUON: memory card, sector %u not written\n", s.at / 512);
			}
			fsync(fd);
			close(fd);
		}
		card_writes--;
	});
}

static void card_insert(const char *path)
{
	fileTYPE f;
	memset(card.data, 0, sizeof(card.data));
	snprintf(card.path, sizeof(card.path), "%s", path);
	card.in = path[0] && FileOpen(&f, path);
	if (!card.in) return;
	FileReadAdv(&f, card.data, sizeof(card.data));
	FileClose(&f);
}

static int card_sector(int op, uint64_t lba, int ack)
{
	uint8_t *data = card.data + lba * 512;
	if (!op) return -1;
	if (!card.in || lba >= NUON_CARD_SAV / 512) return 0;

	EnableIO();
	if (op == 2)
	{
		spi_w(UIO_SECTOR_WR | ack);
		spi_block_read(data, user_io_get_width(), 512);
		card.changed[lba] = true;
		if (!card.waiting) card.write_at = GetTimer(100);
		card.waiting = true;
	}
	else
	{
		spi_w(UIO_SECTOR_RD | ack);
		spi_block_write(data, user_io_get_width(), 512);
	}
	DisableIO();
	return 1;
}

// The BIOS wants to find this at the start of a card. A blank image gets one, any other is left alone
static void format_card(const char *path)
{
	static const uint8_t head[28] = {
		0x06, 0x66, 0x00, 0x02,  0, 0, 0, 0,     // magic, type: data only
		0x00, 0x00, 0x00, 0x40,                  // bytes in a sector: the BIOS writes no less than one, and slowly
		0x00, 0x02, 0x00, 0x00                   // size
	};
	uint8_t old[64], block[64] = {};
	fileTYPE f;
	if (!FileOpenEx(&f, path, O_RDWR | O_SYNC)) return;
	memcpy(block, head, sizeof(head));
	strcpy((char *)block + 24, "MiSTer memory card");
	if (f.size >= NUON_CARD_SAV && FileReadAdv(&f, old, sizeof(old)) == sizeof(old))
	{
		bool blank = true;
		for (uint8_t b : old) if (b != old[0] || (b && b != 0xFF)) blank = false;
		if (blank && FileSeek(&f, 0, SEEK_SET)) FileWriteAdv(&f, block, sizeof(block));
	}
	FileClose(&f);
}

void nuon_set_image(int index, const char *filename)
{
	const char *path = (filename && filename[0]) ? filename : "";
	if (index == NUON_SLOT_CARD)
	{
		// It may be the same file again
		card_write_back();
		while (card_writes) usleep(1000);
		card_in = path[0] && FileExists(path);
		if (card_in) format_card(path);
		card_insert(card_in ? path : "");
	}
	if (index == NUON_SLOT_DISC && path[0] && !user_io_status_get("[0]") && CheckTimer(started_at))
	{
		snprintf(disc_next, sizeof(disc_next), "%s", path);
		if (disc_state == DISC_IN) disc_state = DISC_WAITS_FOR_MENU;
		return;
	}
	if (index == NUON_SLOT_DISC) disc_state = DISC_IN;
	mount_image(index, path);
}

int nuon_sd_service(int disk, fileTYPE *, int op, uint64_t lba, int sz, int ack)
{
	if (!is_nuon()) return 0;
	if (disk == NUON_SLOT_CARD) return card_sector(op, lba, ack);
	if (disk != NUON_SLOT_DISC) return 0;
	if (!(op & 1)) return -1;

	static uint8_t buf[UIO_BUFFER_SIZE];
	uint32_t xfer = (sz <= 0) ? 0U : ((uint32_t)sz > sizeof(buf) ? (uint32_t)sizeof(buf) : (uint32_t)sz);
	uint64_t byte_off = (uint64_t)(uint32_t)lba * 512ULL;

	diskled_on();
	nuon_disc_read(byte_off, buf, xfer);

	EnableIO();
	spi_w(UIO_SECTOR_RD | ack);
	spi_block_write(buf, user_io_get_width(), xfer);
	DisableIO();
	return 1;
}

void nuon_poll()
{
	nuon_bitstream_poll();
	if (card.waiting && CheckTimer(card.write_at)) card_write_back();
	if (disc_state == DISC_WAITS_FOR_MENU && !user_io_osd_is_visible())
	{
		user_io_status_set("[15]", 1);
		user_io_status_set("[15]", 0);
		disc_at = GetTimer(1000);
		disc_state = DISC_WAITS_FOR_TRAY;
	}
	else if (disc_state == DISC_WAITS_FOR_TRAY && CheckTimer(disc_at))
	{
		disc_state = DISC_IN;
		mount_image(NUON_SLOT_DISC, disc_next);
	}
	if (g_notice[0] && !user_io_osd_is_visible())
	{
		Info(g_notice, 4000);
		g_notice[0] = 0;
	}
}

char is_nuon()
{
	static int is_nuon_type = 0;
	if (!is_nuon_type)
	{
		is_nuon_type = strcasecmp(user_io_get_core_name(1), "NUON") ? 2 : 1;
		if (is_nuon_type == 1)
		{
			sd_service = nuon_sd_service;
			core_poll = nuon_poll;
		}
	}
	return (is_nuon_type == 1);
}
