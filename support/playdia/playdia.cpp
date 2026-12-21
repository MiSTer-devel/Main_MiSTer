#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "../../file_io.h"
#include "../../user_io.h"
#include "../../spi.h"
#include "../../hardware.h"
#include "../../menu.h"
#include "../arcade/mra_loader.h"
#include "playdia.h"
#include "playdia_cd.h"

// The core's disc link. Slot 0 offers sector requests and takes PDS1 replies; slot 1
// asks for a fence before the core reuses request keys.
//   ioctl 0x0100  PDT1 TOC: magic, generation, first LBA, lead-out LBA, track count,
//                 then 16 bytes per track: number, mode, 2 zero bytes, first LBA,
//                 index 01 LBA, end LBA. No tracks means no disc.
//   ioctl 0x0101  PDF1 fence reply: magic, the epoch from slot 1.
//   PDS1 sector reply (4096 bytes): magic, request key, generation, status byte,
//                 reserved byte, payload length, 2352 raw bytes for status 0.
// A request key holds a signed 20-bit LBA under a 12-bit attempt number.
// Numbers are little endian.
#define TOC_INDEX    0x0100
#define FENCE_INDEX  0x0101
#define COLD_EPOCH   1
#define NO_MEDIA     6
#define RECORD_SIZE  4096

static uint32_t generation;
static int session;      // the core has had a TOC from this Main
static int epoch_known;  // a session set up by a data request has not seen the core's epoch
static uint32_t last_epoch;

static void put_le32(uint8_t *out, uint32_t value)
{
	for (int i = 0; i < 4; i++) out[i] = (uint8_t)(value >> (8 * i));
}

static void download(uint16_t index, const uint8_t *data, uint32_t size)
{
	user_io_set_aindex(index);
	user_io_set_download(1);
	user_io_file_tx_data(data, size);
	user_io_set_download(0);
}

static void send_toc()
{
	static uint8_t toc[20 + 16 * 99];
	memset(toc, 0, sizeof(toc));
	memcpy(toc, "PDT1", 4);
	put_le32(toc + 4, generation);
	const playdia_cd_track *tracks;
	const int count = playdia_cd_tracks(&tracks);
	if (count)
	{
		put_le32(toc + 8, tracks[0].first);
		put_le32(toc + 12, tracks[count - 1].end);
		toc[16] = count;
	}
	for (int i = 0; i < count; i++)
	{
		uint8_t *out = toc + 20 + 16 * i;
		out[0] = tracks[i].number;
		out[1] = tracks[i].mode;
		put_le32(out + 4, tracks[i].first);
		put_le32(out + 8, tracks[i].index01);
		put_le32(out + 12, tracks[i].end);
	}
	download(TOC_INDEX, toc, 20 + 16 * count);
}

// The core keeps its session when only Main restarts, so the first fence can carry
// any epoch; a new Main has no older replies to discard.
static void ack_fence(uint32_t epoch)
{
	if (epoch == COLD_EPOCH || !session) send_toc();
	else if (epoch_known && epoch != last_epoch && epoch != last_epoch + 1) return;

	uint8_t ack[8] = {'P', 'D', 'F', '1'};
	put_le32(ack + 4, epoch);
	download(FENCE_INDEX, ack, sizeof(ack));
	last_epoch = epoch;
	epoch_known = 1;
	session = 1;
}

static int mount_disc(const char *filename)
{
	if (filename[0])
	{
		if (!playdia_cd_load(filename)) return 0;
	}
	else if (playdia_cd_tracks(NULL)) playdia_cd_unload();
	else return 1;

	generation++;
	user_io_file_mount(filename, PLAYDIA_SLOT_CD);
	if (session) send_toc();
	// Savestates follow the disc; with no disc they stay out of the last disc's files.
	if (filename[0]) process_ss(filename);
	else process_ss("", 0);
	return 1;
}

// A failed mount keeps the disc in.
void playdia_set_image(int index, const char *filename)
{
	if (index == PLAYDIA_SLOT_CD) mount_disc(filename ? filename : "");
}

// An MGL disc goes in before the core leaves reset, like a disc left in the drive.
void playdia_mgl_premount()
{
	mgl_struct *mgl = mgl_get();
	int kept = 0;
	for (int i = 0; i < mgl->count; i++)
	{
		mgl_item_struct *it = &mgl->item[i];
		if (it->action == MGL_ACTION_LOAD && it->type == 'S' && it->index == PLAYDIA_SLOT_CD)
		{
			char path[1024];
			if (it->path[0] == '/') snprintf(path, sizeof(path), "%s", it->path);
			else snprintf(path, sizeof(path), "%s/%s", HomeDir(), it->path);
			if (mount_disc(path))
			{
				printf("Playdia: MGL disc mounted before reset: %s\n", path);
				StoreIdx_S(PLAYDIA_SLOT_CD, path);
				user_io_store_filename(path);
			}
			continue;
		}
		if (kept != i) mgl->item[kept] = *it;
		kept++;
	}
	mgl->count = kept;
}

// Each request is answered in the poll that read its key, or not at all, so a fence
// never overtakes a reply. A sector still being read gets no reply: the core keeps
// offering the request until its timeout (about 0.25 s), then counts it as failed.
int playdia_sd_service(int disk, fileTYPE *, int op, uint64_t lba, int, int ack)
{
	if (!is_playdia()) return 0;
	if (!(op & 1)) return -1;
	const uint32_t key = (uint32_t)lba;
	if (disk == PLAYDIA_SLOT_FENCE)
	{
		ack_fence(key);
		return 1;
	}

	// A core left serving by an earlier Main sends no fence. The TOC may cancel this
	// request, so a later poll serves whatever is then offered.
	if (!session)
	{
		send_toc();
		session = 1;
		return -1;
	}

	static uint8_t record[RECORD_SIZE];
	memset(record, 0, sizeof(record));
	int sector_lba = (int)(key << 12) >> 12;
	int status = playdia_cd_tracks(NULL) ? playdia_cd_take(sector_lba, record + 16) : NO_MEDIA;
	if (status == PLAYDIA_CD_MISS) return -1;

	memcpy(record, "PDS1", 4);
	put_le32(record + 4, key);
	put_le32(record + 8, generation);
	record[12] = status;
	if (status == PLAYDIA_CD_RAW)
	{
		record[14] = PLAYDIA_CD_SECTOR & 0xFF;
		record[15] = PLAYDIA_CD_SECTOR >> 8;
	}

	diskled_on();
	EnableIO();
	spi_w(UIO_SECTOR_RD | ack);
	spi_block_write(record, user_io_get_width(), sizeof(record));
	DisableIO();
	return 1;
}

char is_playdia()
{
	static int is_playdia_type = 0;
	if (!is_playdia_type)
	{
		is_playdia_type = strcasecmp(user_io_get_core_name(1), "Playdia") ? 2 : 1;
		if (is_playdia_type == 1) sd_service = playdia_sd_service;
	}
	return (is_playdia_type == 1);
}
