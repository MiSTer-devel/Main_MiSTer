#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <stdbool.h>
#include <fcntl.h>
#include <time.h>
#include <ios>
#include <fstream>
#include <iostream>
#include <string>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>

#include "support/x86/x86.h"
#include "support/vhd/vhdcfg.h"
#include "support/minimig/minimig.h"
#include "support/minimig/minimig_hdd.h"
#include "spi.h"
#include "user_io.h"
#include "file_io.h"
#include "hardware.h"
#include "ide.h"
#include "ide_cdrom.h"

#if 0
	#define dbg_printf     printf
	#define dbg_print_regs ide_print_regs
	#define dbg_hexdump    hexdump
#else
	#define dbg_printf(...)   void()
	#define dbg_print_regs    void
	#define dbg_hexdump(...)  void()
#endif

#if 0
	#define dbg2_printf     printf
#else
	#define dbg2_printf(...)   void()
#endif

#define IDE0_BASE 0xF000
#define IDE1_BASE 0xF100

#define ide_send_data(databuf, size) ide_sendbuf(ide, 255, (size), (uint16_t*)(databuf))
#define ide_recv_data(databuf, size) ide_recvbuf(ide, 255, (size), (uint16_t*)(databuf))

#define SWAP(a)  ((((a)&0x000000ff)<<24)|(((a)&0x0000ff00)<<8)|(((a)&0x00ff0000)>>8)|(((a)&0xff000000)>>24))

void ide_reg_set(ide_config *ide, uint16_t reg, uint16_t value)
{
	EnableIO();
	spi8(UIO_DMA_WRITE);
	spi32_w(ide->base + reg);
	spi_w(value);
	DisableIO();
}

void ide_sendbuf(ide_config *ide, uint16_t reg, uint32_t length, uint16_t *data)
{
	EnableIO();
	fpga_spi_fast(UIO_DMA_WRITE);
	fpga_spi_fast(ide->base + reg);
	fpga_spi_fast(0);
	fpga_spi_fast_block_write(data, length);
	DisableIO();
}

void ide_recvbuf(ide_config *ide, uint16_t reg, uint32_t length, uint16_t *data)
{
	EnableIO();
	fpga_spi_fast(UIO_DMA_READ);
	fpga_spi_fast(ide->base + reg);
	fpga_spi_fast(0);
	fpga_spi_fast_block_read(data, length);
	DisableIO();
}

const uint32_t ide_io_max_size = 32;
#define IDE_CMD_MAX_SECTORS 256
uint8_t ide_buf[ide_io_max_size * 512];

ide_config ide_inst[2] = {};

uint16_t ide_check()
{
	uint16_t res;
	EnableIO();
	res = spi_w(UIO_DMA_SDIO);
	if (!res) res = (uint8_t)spi_w(0);
	DisableIO();
	return res;
}

static uint8_t ide_rd_buf[2][2][IDE_CMD_MAX_SECTORS * 512];
static uint8_t ide_wr_buf[2][IDE_CMD_MAX_SECTORS * 512];
static uint8_t ide_rd_active[2] = {};
static uint32_t ide_rd_active_offset[2] = {};

enum ide_io_job_type
{
	IDE_IO_JOB_NONE,
	IDE_IO_JOB_WRITE,
	IDE_IO_JOB_READ
};

struct ide_io_worker
{
	pthread_t thread;
	pthread_mutex_t mutex;
	pthread_cond_t cond;
	fileTYPE *file;
	uint8_t *buffer;
	int fd;
	uint64_t offset;
	uint32_t length;
	uint32_t read_lba;
	uint32_t read_sectors;
	ide_io_job_type job_type;
	uint8_t buffer_slot;
	int saved_errno;
	uint8_t index;
	bool started;
	bool pending;
	bool completed;
	bool error;
	bool quit;
};

static ide_io_worker ide_io_workers[2] = {};

struct ide_read_cache
{
	fileTYPE *file;
	uint32_t lba;
	uint32_t sectors;
	uint8_t slot;
	uint32_t offset;
	int saved_errno;
	bool valid;
	bool error;
};

static ide_read_cache ide_read_cache_data[2] = {};

static inline uint8_t ide_channel(ide_config *ide)
{
	return (ide == &ide_inst[1]) ? 1 : 0;
}

static inline uint8_t *ide_xfer_buf(ide_config *ide)
{
	uint8_t channel = ide_channel(ide);
	return ide_rd_buf[channel][ide_rd_active[channel]] + (size_t)ide_rd_active_offset[channel] * 512;
}

static inline uint8_t *ide_write_buf(ide_config *ide)
{
	return ide_wr_buf[ide_channel(ide)];
}

static int ide_flush_write(ide_config *ide);
static int ide_wait_io_job(ide_config *ide);
static int ide_drain_write(ide_config *ide);
static void ide_invalidate_read_cache(ide_config *ide);

static void ide_flush_image(fileTYPE *file)
{
	if (!file) return;
	for (int i = 0; i < 2; i++)
	{
		for (int j = 0; j < 2; j++)
		{
			if (ide_inst[i].drive[j].f == file)
			{
				ide_drain_write(&ide_inst[i]);
				ide_invalidate_read_cache(&ide_inst[i]);
			}
		}
	}
}

static uint64_t ide_time_us()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000ULL + ts.tv_nsec / 1000;
}

// Wait for the core to take or supply the next block of a transfer. The
// Amiga can be held in the A2065 interrupt server meanwhile: it acknowledges
// CSR0 and loops until the bits clear, which needs a2065_poll() to apply the
// write. Without it here neither side ever proceeds.
// a2065_poll() costs an uncached DDR3 read and a recv() each call, so it runs
// on every 16th miss only: the core usually answers within a few checks, and
// the handshake latency of every block would otherwise pay for it.
#define IDE_WAIT_REQ_US 1000

static uint16_t ide_wait_req(ide_config *ide)
{
	uint32_t spins = 0;
	uint64_t start = ide_time_us();
	uint32_t other_bitoff = ide->bitoff ? 0 : 3;

	while (1)
	{
		uint16_t all = ide_check();
		uint16_t req = (all >> ide->bitoff) & 7;
		if (req) return req;
		if ((all >> other_bitoff) & 7) return 0;

		if (!(++spins & 15))
		{
			a2065_poll();
			if ((ide_time_us() - start) >= IDE_WAIT_REQ_US) return 0;
		}
	}
}

int ide_img_mount(fileTYPE *f, const char *name, int rw)
{
	ide_flush_image(f);
	FileClose(f);
	int writable = 0, ret = 0;

	int len = strlen(name);
	if (len)
	{
		const char *ext = name + len - 4;
		if (!strncasecmp(".chd", ext, 4))
		{
			ret = 1;
		}
		else {
			writable = rw && FileCanWrite(name);
			ret = FileOpenEx(f, name, writable ? (O_RDWR | FileGetSyncFlag()) : O_RDONLY);
			if (!ret) printf("Failed to open file %s\n", name);
			else strcpy(f->path, name);
		}
	}

	if (!ret)
	{
		f->size = 0;
		return 0;
	}

	printf("Mount %s as %s\n", name, writable ? "read-write" : "read-only");
	return 1;
}

void ide_print_regs(regs_t *regs)
{
	printf("\nIDE regs:\n");
	printf("   io_done:  %02X\n", regs->io_done);
	printf("   features: %02X\n", regs->features);
	printf("   sec_cnt:  %02X\n", regs->sector_count);
	printf("   sector:   %02X\n", regs->sector);
	printf("   cylinder: %04X\n", regs->cylinder);
	printf("   head:     %02X\n", regs->head);
	printf("   drv:      %02X\n", regs->drv);
	printf("   lba:      %02X\n", regs->lba);
	printf("   command:  %02X\n", regs->cmd);
}

void ide_get_regs(ide_config *ide)
{
	uint32_t data[3];
	ide_recvbuf(ide, 0, 6, (uint16_t*)data);

	ide->regs.io_done = (uint8_t)(data[0] & 1);
	ide->regs.io_fast = (uint8_t)(data[0] & 2);
	ide->regs.features = (uint8_t)(data[0] >> 8);
	ide->regs.sector_count = (uint8_t)(data[0] >> 16);
	ide->regs.sector = (uint8_t)(data[0] >> 24);

	ide->regs.cylinder = data[1] & 0xFFFF;
	ide->regs.head = (data[2] >> 16) & 0xF;
	ide->regs.drv = (data[2] >> 20) & 1;
	ide->regs.lba = (data[2] >> 22) & 1;
	ide->regs.cmd = data[2] >> 24;

	ide->regs.error = 0;
	ide->regs.status = 0;

	dbg_print_regs(&ide->regs);
}

void ide_set_regs(ide_config *ide)
{
	// Auto-assert DSC for non-CD drives only; let each ATAPI command set its own status.
	if (!ide->drive[ide->regs.drv].cd && !(ide->regs.status & (ATA_STATUS_BSY | ATA_STATUS_ERR)))
	{
		ide->regs.status |= ATA_STATUS_DSC;
	}

	uint8_t data[12] =
	{
		(uint8_t)((ide->drive[ide->regs.drv].cd) ? 0x80 : ide->regs.io_size),
		(uint8_t)(ide->regs.error),
		(uint8_t)(ide->regs.sector_count),
		(uint8_t)(ide->regs.sector),

		(uint8_t)(ide->regs.cylinder),
		(uint8_t)(ide->regs.cylinder >> 8),
		(uint8_t)(ide->regs.cylinder >> 16),
		(uint8_t)(ide->regs.cylinder >> 24),

		(uint8_t)(ide->drive[ide->regs.drv].cd ? ide->regs.pkt_io_size : 0),
		(uint8_t)(ide->drive[ide->regs.drv].cd ? ide->regs.pkt_io_size >> 8 : 0),
		(uint8_t)((ide->regs.lba ? 0xE0 : 0xA0) | (ide->regs.drv ? 0x10 : 0x00) | ide->regs.head),
		(uint8_t)(ide->regs.status)
	};

	//hexdump(data, 12, ide->base);
	ide_sendbuf(ide, 0, 6, (uint16_t*)data);
}

static void calc_geometry(chs_t *chs, uint64_t size)
{
	uint32_t head = 0, cyl = 0, spt = 0;
	uint32_t sptt[] = { 63, 127, 255, 0 };
	uint32_t total = size / 512;
	for (int i = 0; sptt[i] != 0; i++)
	{
		spt = sptt[i];
		for (head = 4; head <= 16; head++)
		{
			cyl = total / (head * spt);
			if (total <= 1024 * 1024)
			{
				if (cyl <= 1023) break;
			}
			else
			{
				if (cyl < 16383) break;
				if (cyl < 32767 && head >= 5) break;
				if (cyl <= 65536) break;
			}
		}
		if (head <= 16) break;
	}

	chs->cylinders = cyl;
	chs->heads = (uint16_t)head;
	chs->sectors = (uint16_t)spt;
}

static void get_rdb_geometry(RigidDiskBlock *rdb, chs_t *chs, uint64_t size)
{
	chs->heads = SWAP(rdb->rdb_Heads);
	chs->sectors = SWAP(rdb->rdb_Sectors);
	chs->cylinders = SWAP(rdb->rdb_Cylinders);
	if (chs->sectors > 255 || chs->heads > 16)
	{
		printf("ATTN: Illegal CHS value(s).");
		if (!(chs->sectors & 1) && (chs->sectors < 512) && (chs->heads <= 8))
		{
			printf(" Translate: sectors %d->%d, heads %d->%d.\n", chs->sectors, chs->sectors / 2, chs->heads, chs->heads * 2);
			chs->sectors /= 2;
			chs->heads *= 2;
			return;
		}

		printf(" DANGEROUS: Cannot translate to legal CHS values. Re-calculate the CHS.\n");
		calc_geometry(chs, size);
	}
}

static void guess_geometry(fileTYPE *f, chs_t *chs, int allow_vrdb)
{
	uint8_t flg = 0;
	chs->offset = 0;

	for (int i = 0; i < 16; ++i)
	{
		struct RigidDiskBlock *rdb = (struct RigidDiskBlock *)ide_buf;
		if (!FileReadSec(f, ide_buf)) break;
		for (int i = 0; i < 512; i++) flg |= ide_buf[i];

		if (rdb->rdb_ID == RDB_MAGIC)
		{
			printf("Found RDB header -> native Amiga image.\n");
			get_rdb_geometry(rdb, chs, f->size);
			return;
		}
	}

	if (allow_vrdb && flg)
	{
		chs->heads = 16;
		chs->sectors = 128;

		for (int i = 32; i <= 2048; i <<= 1)
		{
			int cylinders = f->size / (512 * i) + 1;
			if (cylinders < 65536)
			{
				chs->sectors = (i < 128) ? i : 128;
				chs->heads = i / chs->sectors;
				break;
			}
		}

		int spc = chs->heads * chs->sectors;
		chs->cylinders = f->size / (512 * spc) + 1;
		if (chs->cylinders > 65535) chs->cylinders = 65535;
		chs->offset = -spc;
		printf("No RDB header found in HDF image. Assume it's image of single partition. Use Virtual RDB header.\n");
	}
	else
	{
		calc_geometry(chs, f->size);
		if(allow_vrdb) printf("No RDB header found. Possible non-Amiga or empty image.\n");
	}
}

static void ide_set_geometry(drive_t *drive, uint16_t sectors, uint16_t heads)
{
	int info = 0;
	if (drive->heads != heads || drive->spt != sectors)
	{
		info = 1;
		printf("SPT=%d, Heads=%d\n", sectors, heads);
	}

	drive->heads = heads ? heads : 16;
	drive->spt = sectors ? sectors : 256;

	uint32_t cylinders = drive->f->size / (drive->heads * drive->spt * 512);
	if (drive->offset)
	{
		cylinders++;
		drive->offset = drive->heads * drive->spt;
	}
	if (cylinders > 65535) cylinders = 65535;

	//Maximum 137GB images are supported.
	drive->cylinders = cylinders;
	if(info) printf("New SPT=%d, Heads=%d, Cylinders=%d\n", drive->spt, drive->heads, drive->cylinders);
}

static uint32_t checksum_rdb(uint32_t *p, int set)
{
	uint32_t count = SWAP(p[1]);
	uint32_t result = 0;
	if (set) p[2] = 0;

	for (uint32_t i = 0; i < count; ++i) result += SWAP(p[i]);
	if (!set) return result;

	result = 0 - result;
	p[2] = SWAP(result);
	return 0;
}

static void fill_fake_rdb(drive_t *drive, uint32_t sector, int cnt, uint8_t *buf)
{
	printf("fill_fake_rdb(%u,%d)\n", sector, cnt);

	uint8_t *buff = buf;
	memset(buf, 0, (size_t)cnt * 512);

	while (cnt)
	{
		// if we're asked for LBA 0 we create an RDSK block, and if LBA 1, a PART block
		if (sector == 0)
		{
			// RDB
			struct RigidDiskBlock *rdb = (struct RigidDiskBlock *)buff;
			rdb->rdb_ID = 'R' << 24 | 'D' << 16 | 'S' << 8 | 'K';
			rdb->rdb_Summedlongs = 0x40;
			rdb->rdb_HostID = 0x07;
			rdb->rdb_BlockBytes = 0x200;
			rdb->rdb_Flags = 0x12;                 // (Disk ID valid, no LUNs after this one)
			rdb->rdb_BadBlockList = 0xffffffff;    // We don't provide a bad block list
			rdb->rdb_PartitionList = 1;
			rdb->rdb_FileSysHeaderList = 0xffffffff;
			rdb->rdb_DriveInit = 0xffffffff;
			rdb->rdb_Reserved1[0] = 0xffffffff;
			rdb->rdb_Reserved1[1] = 0xffffffff;
			rdb->rdb_Reserved1[2] = 0xffffffff;
			rdb->rdb_Reserved1[3] = 0xffffffff;
			rdb->rdb_Reserved1[4] = 0xffffffff;
			rdb->rdb_Reserved1[5] = 0xffffffff;
			rdb->rdb_Cylinders = drive->cylinders;
			rdb->rdb_Sectors = drive->spt;
			rdb->rdb_Heads = drive->heads;
			rdb->rdb_Interleave = 1;
			rdb->rdb_Park = rdb->rdb_Cylinders;
			rdb->rdb_WritePreComp = rdb->rdb_Cylinders;
			rdb->rdb_ReducedWrite = rdb->rdb_Cylinders;
			rdb->rdb_StepRate = 3;
			rdb->rdb_RDBBlocksLo = 0;
			rdb->rdb_RDBBlocksHi = 1;
			rdb->rdb_LoCylinder = 1;
			rdb->rdb_HiCylinder = rdb->rdb_Cylinders - 1;
			rdb->rdb_CylBlocks = rdb->rdb_Heads * rdb->rdb_Sectors;
			rdb->rdb_AutoParkSeconds = 0;
			rdb->rdb_HighRDSKBlock = 1;
			// field by field: one strcpy of the 28 chars into rdb_DiskVendor[8] overruns the array
			memcpy(rdb->rdb_DiskVendor, "DON'T   ", 8);
			memcpy(rdb->rdb_DiskProduct, "REPARTITION!    ", 16);
			memcpy(rdb->rdb_DiskRevision, "0.00", 4);
			uint32_t *p = (uint32_t*)buff;
			for (int i = 0; i < 40; i++) p[i] = SWAP(p[i]);
		}
		else if(sector == 1)
		{
			// Partition
			struct PartitionBlock *pb = (struct PartitionBlock *)buff;
			pb->pb_ID = 'P' << 24 | 'A' << 16 | 'R' << 8 | 'T';
			pb->pb_Summedlongs = 0x40;
			pb->pb_HostID = 0x07;
			pb->pb_Next = 0xffffffff;
			pb->pb_Flags = 0x1; // bootable
			pb->pb_DevFlags = 0;
			strcpy(pb->pb_DriveName, "0HD\003");  // "DHx" BCPL string
			pb->pb_DriveName[0] = drive->drvnum + '0';
			pb->pb_Environment.de_TableSize = 0x10;
			pb->pb_Environment.de_SizeBlock = 0x80;
			pb->pb_Environment.de_Surfaces = drive->heads;
			pb->pb_Environment.de_SectorPerBlock = 1;
			pb->pb_Environment.de_BlocksPerTrack = drive->spt;
			pb->pb_Environment.de_Reserved = 2;
			pb->pb_Environment.de_LowCyl = 1;
			pb->pb_Environment.de_HighCyl = drive->cylinders - 1;
			pb->pb_Environment.de_NumBuffers = 30;
			pb->pb_Environment.de_MaxTransfer = 0xffffff;
			pb->pb_Environment.de_Mask = 0x7ffffffe;
			pb->pb_Environment.de_DosType = 0x444f5301;
			uint32_t *p = (uint32_t*)buff;
			for (int i = 0; i < 64; i++) p[i] = SWAP(p[i]);
		}
		else
		{
			break;
		}

		checksum_rdb((uint32_t*)buff, 1);
		//hexdump(buff, 256);
		cnt--;
		sector++;
		buff += 512;
	}
}

void ide_img_set(uint32_t drvnum, fileTYPE *f, int cd, int sectors, int heads, int offset, int type)
{
	int drv = (drvnum & 1);
	int port = (drvnum >> 1);

	drive_t *drive = &ide_inst[port].drive[drv];
	ide_drain_write(&ide_inst[port]);
	ide_inst[port].xfer_write_error = 0;
	ide_invalidate_read_cache(&ide_inst[port]);

	ide_inst[port].base = port ? IDE1_BASE : IDE0_BASE;
	ide_inst[port].drive[drv].drvnum = drvnum;

	if (drive->f && (f != drive->f) && drive->f->opened())
	{
		FileClose(drive->f);
	}

	drive->f = f;

	drive->cylinders = 0;
	drive->heads = 0;
	drive->spt = 0;
	drive->spb = 16;
	drive->offset = 0;
	drive->type = 0;

	drive->present = f ? 1 : 0;
	ide_inst[port].state = IDE_STATE_RESET;
	ide_inst[port].bitoff = port * 3;

	drive->cd = drive->present && cd;

	if (f && drive->placeholder && !drive->cd)
	{
		printf("Cannot hot-mount HDD image to CD!\n");
		FileClose(drive->f);
		drive->f = 0;
		f = 0;
		drive->present = 0;
	}

	drive->placeholder = drive->allow_placeholder;
	if (drive->placeholder && drive->present && !drive->cd) drive->placeholder = 0;
	if (drive->placeholder) drive->cd = 1;

	ide_reg_set(&ide_inst[port], 6, ((drive->present || drive->placeholder) ? 9 : 8) << (drv * 4));
	ide_reg_set(&ide_inst[port], 6, 0x200);

	if(drive->f)
	{
		if (!drive->chd_f) drive->total_sectors = (drive->f->size / 512);
	}
	else
	{
		drive->total_sectors = 0;
	}

	if (!drive->cd)
	{
		if (drive->present)
		{
			if (!drive->chd_f)
			{
				if (parse_vhd_config(drive)) ide_set_geometry(drive, sectors, heads);
				else ide_set_geometry(drive, drive->spt, drive->heads);
			}
			else ide_set_geometry(drive, sectors, heads);
			if (offset && drive->cylinders < 65535) drive->cylinders++;
			drive->offset = offset;
			drive->type = type;
		}

		uint16_t identify[256] =
		{
			0x0040, 											//word 0
			drive->cylinders,									//word 1 cylinders         (used by e.g. ao486)
			0x0000,												//word 2 reserved
			drive->heads,										//word 3 heads             (used by e.g. ao486)
			(uint16_t)(512 * drive->spt),						//word 4 bytes per track
			512,												//word 5 bytes per sector  (used by e.g. ao486)
			drive->spt,											//word 6 sectors per track (used by e.g. ao486)
			0x0000,												//word 7 vendor specific
			0x0000,												//word 8 vendor specific
			0x0000,												//word 9 vendor specific
			('A' << 8) | 'O',									//word 10
			('H' << 8) | 'D',									//word 11
			('0' << 8) | '0',									//word 12
			('0' << 8) | '0',									//word 13
			('0' << 8) | ' ',									//word 14
			(' ' << 8) | ' ',									//word 15
			(' ' << 8) | ' ',									//word 16
			(' ' << 8) | ' ',									//word 17
			(' ' << 8) | ' ',									//word 18
			(' ' << 8) | ' ',									//word 19
			3,   												//word 20 buffer type
			512,												//word 21 cache size
			4,													//word 22 number of ecc bytes
			0,0,0,0,											//words 23..26 firmware revision
			(' ' << 8) | ' ',									//words 27..46 model number
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			0x8020,												//word 47 max multiple sectors
			1,													//word 48 dword io
			1 << 9,												//word 49 lba supported
			0x4001,												//word 50 reserved
			0x0200,												//word 51 pio timing
			0x0200,												//word 52 pio timing
			0x0007,												//word 53 valid fields
			drive->cylinders, 									//word 54
			drive->heads,										//word 55
			drive->spt,											//word 56
			(uint16_t)(drive->total_sectors & 0xFFFF),			//word 57
			(uint16_t)(drive->total_sectors >> 16),				//word 58
			0x110,												//word 59 multiple sectors
			(uint16_t)(drive->total_sectors & 0xFFFF),			//word 60 LBA-28
			(uint16_t)(drive->total_sectors >> 16),				//word 61 LBA-28
			0x0000,												//word 62 single word dma modes
			0x0000,												//word 63 multiple word dma modes
			0x0000,												//word 64 pio modes
			120,120,120,120,									//word 65..68
			0,0,0,0,0,0,0,0,0,0,0,								//word 69..79
			0x007E,												//word 80 ata modes
			0x0000,												//word 81 minor version number
			(1 << 14) | (1 << 9), 								//word 82 supported commands
			(1 << 14) | (1 << 13) | (1 << 12),					//word 83
			1 << 14,	    									//word 84
			(1 << 14) | (1 << 9),  								//word 85
			(1 << 14) | (1 << 13) | (1 << 12),					//word 86
			1 << 14,	    									//word 87
			0x0000,												//word 88
			0,0,0,0,											//word 89..92
			(1 << 14) | (1 << 13) | (1 << 9) | (1 << 8) | (1 << 3) | (1 << 1) | (1 << 0), //word 93
			0,0,0,0,0,0,										//word 94..99
			(uint16_t)(drive->total_sectors & 0xFFFF),			//word 100 LBA-48
			(uint16_t)(drive->total_sectors >> 16),				//word 101 LBA-48
			0,													//word 102 LBA-48
			0,													//word 103 LBA-48

			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,	//word 104..127

			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,					//word 128..255
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
		};
		for (int i = 0; i < 256; i++) drive->id[i] = identify[i];
	}
	else
	{
		uint16_t identify[256] =
		{
			0x8580, 											//word 0
			0x0000, 											//word 1
			0x0000,												//word 2 reserved
			0x0000,												//word 3
			0x0000,												//word 4
			0x0000,												//word 5
			0x0000,												//word 6
			0x0000,												//word 7 vendor specific
			0x0000,												//word 8 vendor specific
			0x0000,												//word 9 vendor specific
			('A' << 8) | 'O',									//word 10
			('C' << 8) | 'D',									//word 11
			('0' << 8) | '0',									//word 12
			('0' << 8) | '0',									//word 13
			('0' << 8) | ' ',									//word 14
			(' ' << 8) | ' ',									//word 15
			(' ' << 8) | ' ',									//word 16
			(' ' << 8) | ' ',									//word 17
			(' ' << 8) | ' ',									//word 18
			(' ' << 8) | ' ',									//word 19
			0x0000,												//word 20 buffer type
			0x0000,												//word 21 cache size
			0x0000,												//word 22 number of ecc bytes
			0,0,0,0,											//words 23..26 firmware revision
			(' ' << 8) | ' ',									//words 27..46 model number
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			(' ' << 8) | ' ',
			0x0000,												//word 47
			0x0000,												//word 48
			1 << 9,												//word 49 lba supported
			0x0000,												//word 50
			0x0000,												//word 51
			0x0000,												//word 52
			0x0007,												//word 53 valid fields
			0x0000,												//word 54
			0x0000,												//word 55
			0x0000,												//word 56
			0x0000,												//word 57
			0x0000,												//word 58
			0x0000,												//word 59
			0x0000,												//word 60
			0x0000,												//word 61
			0x0000,												//word 62
			0x0000,												//word 63 multiple word dma modes
			0x0000,												//word 64 pio modes
			120,120,120,120,									//word 65..68
			0,0,0,0,0,0,0,0,0,0,0,								//word 69..79
			0x007E,												//word 80 ata modes
			0x0000,												//word 81 minor version number
			(1 << 9) | (1 << 4), 								//word 82 supported commands
			(1 << 14),											//word 83
			1 << 14,	    									//word 84
			(1 << 14) | (1 << 9) | (1 << 4), 					//word 85
			0,													//word 86
			1 << 14,	    									//word 87
			0x0000,												//word 88
			0,0,0,0,											//word 89..92
			1 | (1 << 14) | (1 << 13) | (1 << 9) | (1 << 8) | (1 << 3) | (1 << 1) | (1 << 0), //word 93
			0,0,0,0,0,0,										//word 94..99
			0x0000,												//word 100
			0x0000,												//word 101
			0x0000,												//word 102
			0x0000,												//word 103

			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,	//word 104..127

			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,					//word 128..255
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
		};

		for (int i = 0; i < 256; i++) drive->id[i] = identify[i];
		drive->load_state = (drive->f || drive->chd_f) ? 1 : 3;
	}

	if (ide_inst[port].drive[drv].present)
	{
		char *name = ide_inst[port].drive[drv].f->name;
		for (int i = 0; i < 20; i++)
		{
			if (*name) drive->id[27 + i] = ((*name++) << 8) | 0x20;
			if (*name) drive->id[27 + i] = (drive->id[27 + i] & 0xFF00) | (*name++);
		}
		//hexdump(drive->id, 256);
	}

	printf("HDD%d:\n  present %d\n  hd_cylinders %d\n  hd_heads %d\n  hd_spt %d\n  hd_total_sectors %d\n\n",
		drvnum, drive->present, drive->cylinders, drive->heads, drive->spt, drive->total_sectors);
}

static uint32_t get_lba(ide_config *ide)
{
	uint32_t lba;
	if (ide->regs.lba)
	{
		lba = ide->regs.sector | (ide->regs.cylinder << 8) | (ide->regs.head << 24);
	}
	else
	{
		drive_t *drive = &ide->drive[ide->regs.drv];
		dbg2_printf("  CHS: %d/%d/%d (%d/%d)\n", ide->regs.cylinder, ide->regs.head, ide->regs.sector, drive->heads, drive->spt);
		lba = ide->regs.cylinder;
		lba *= drive->heads;
		lba += ide->regs.head;
		lba *= drive->spt;
		lba += ide->regs.sector - 1;
	}

	dbg2_printf("  LBA: %u\n", lba);
	return lba;
}

static void put_lba(ide_config *ide, uint32_t lba)
{
	lba--;
	dbg2_printf("  putLBA: %u\n", lba);
	if (ide->regs.lba)
	{
		ide->regs.sector = lba;
		lba >>= 8;
		ide->regs.cylinder = lba;
		lba >>= 16;
		ide->regs.head = lba & 0xF;
	}
	else
	{
		drive_t *drive = &ide->drive[ide->regs.drv];
		uint32_t hspt = drive->heads * drive->spt;
		ide->regs.cylinder = lba / hspt;
		lba = lba % hspt;
		ide->regs.head = lba / drive->spt;
		lba = lba % drive->spt;
		ide->regs.sector = lba + 1;
	}
}

inline uint16_t get_cnt(ide_config *ide)
{
	drive_t *drive = &ide->drive[ide->regs.drv];
	dbg2_printf("  Cnt: %d (max = %d)\n", ide->regs.sector_count, drive->spb);
	uint16_t cnt = ide->regs.sector_count;
	if (!cnt || cnt > drive->spb)
	{
		cnt = drive->spb;
		dbg2_printf("  New cnt: %d\n", cnt);
	}
	return cnt;
}

static int ide_pread_fd(int fd, uint8_t *buf, size_t length, uint64_t offset)
{
	if (fd < 0) return 0;
	(void)posix_fadvise(fd, offset, length, POSIX_FADV_SEQUENTIAL);

	size_t done = 0;
	while (done < length)
	{
		ssize_t got = pread64(fd, buf + done, length - done, offset + done);
		if (got < 0 && errno == EINTR) continue;
		if (got <= 0)
		{
			if (got < 0) printf("IDE read failed at %llu (%s)\n", (unsigned long long)(offset + done), strerror(errno));
			return 0;
		}
		done += got;
	}
	return 1;
}

static int ide_pread(fileTYPE *file, uint8_t *buf, size_t length, uint64_t offset)
{
	if (file && file->zip)
		return FileSeek(file, offset, SEEK_SET) && FileReadAdv(file, buf, length) == (int)length;

	int fd = file && file->filp ? fileno(file->filp) : -1;
	if (!ide_pread_fd(fd, buf, length, offset)) return 0;
	file->offset = offset + length;
	return 1;
}

static int ide_pwrite_fd(int fd, const uint8_t *buf, size_t length, uint64_t offset)
{
	if (fd < 0) return 0;

	size_t done = 0;
	while (done < length)
	{
		ssize_t put = pwrite64(fd, buf + done, length - done, offset + done);
		if (put < 0 && errno == EINTR) continue;
		if (put <= 0) return 0;
		done += put;
	}
	return 1;
}

static int ide_pwrite(fileTYPE *file, const uint8_t *buf, size_t length, uint64_t offset)
{
	int fd = file && file->filp ? fileno(file->filp) : -1;
	if (!ide_pwrite_fd(fd, buf, length, offset)) return 0;
	file->offset = offset + length;
	if (file->offset > file->size) file->size = file->offset;
	return 1;
}

static inline ide_io_worker *ide_io_worker_for(ide_config *ide)
{
	return &ide_io_workers[ide_channel(ide)];
}

static void *ide_io_worker_main(void *arg)
{
	ide_io_worker *worker = (ide_io_worker *)arg;

	pthread_mutex_lock(&worker->mutex);
	for (;;)
	{
		while (!worker->pending && !worker->quit)
			pthread_cond_wait(&worker->cond, &worker->mutex);
		if (worker->quit) break;

		int fd = worker->fd;
		uint64_t offset = worker->offset;
		uint32_t length = worker->length;
		ide_io_job_type job_type = worker->job_type;
		uint8_t *buffer = worker->buffer;
		pthread_mutex_unlock(&worker->mutex);

		int error = 0;
		bool ok = job_type == IDE_IO_JOB_WRITE
			? ide_pwrite_fd(fd, buffer, length, offset)
			: ide_pread_fd(fd, buffer, length, offset);
		if (!ok) error = errno ? errno : EIO;

		pthread_mutex_lock(&worker->mutex);
		worker->pending = false;
		worker->completed = true;
		worker->error = error != 0;
		worker->saved_errno = error;
		pthread_cond_broadcast(&worker->cond);
	}
	pthread_mutex_unlock(&worker->mutex);
	return 0;
}

void ide_start_io_workers()
{
	for (int i = 0; i < 2; i++)
	{
		ide_io_worker *worker = &ide_io_workers[i];
		if (worker->started) continue;

		worker->index = i;
		worker->quit = false;
		worker->pending = false;
		worker->completed = false;
		worker->error = false;
		pthread_mutex_init(&worker->mutex, 0);
		pthread_cond_init(&worker->cond, 0);

		pthread_attr_t attr;
		pthread_attr_init(&attr);
		cpu_set_t set;
		CPU_ZERO(&set);
		CPU_SET(0, &set);
		pthread_attr_setaffinity_np(&attr, sizeof(set), &set);
		int rc = pthread_create(&worker->thread, &attr, ide_io_worker_main, worker);
		pthread_attr_destroy(&attr);
		if (rc)
		{
			printf("IDE %d: cannot start I/O worker (%s), using synchronous I/O\n", i, strerror(rc));
			pthread_cond_destroy(&worker->cond);
			pthread_mutex_destroy(&worker->mutex);
			continue;
		}
		worker->started = true;
	}
}

static int ide_wait_io_job(ide_config *ide)
{
	ide_io_worker *worker = ide_io_worker_for(ide);
	if (!worker->started) return 1;

	fileTYPE *file = 0;
	uint64_t offset = 0;
	uint64_t end = 0;
	uint32_t read_lba = 0;
	uint32_t read_sectors = 0;
	uint8_t buffer_slot = 0;
	ide_io_job_type job_type = IDE_IO_JOB_NONE;
	int saved_errno = 0;
	bool error = false;
	bool completed = false;

	pthread_mutex_lock(&worker->mutex);
	while (worker->pending)
		pthread_cond_wait(&worker->cond, &worker->mutex);
	if (worker->completed)
	{
		completed = true;
		file = worker->file;
		offset = worker->offset;
		end = worker->offset + worker->length;
		read_lba = worker->read_lba;
		read_sectors = worker->read_sectors;
		buffer_slot = worker->buffer_slot;
		job_type = worker->job_type;
		error = worker->error;
		saved_errno = worker->saved_errno;
		worker->completed = false;
		worker->file = 0;
	}
	pthread_mutex_unlock(&worker->mutex);

	if (!completed) return 1;
	if (job_type == IDE_IO_JOB_READ)
	{
		uint8_t channel = ide_channel(ide);
		ide_read_cache *cache = &ide_read_cache_data[channel];
		cache->file = file;
		cache->lba = read_lba;
		cache->sectors = read_sectors;
		cache->slot = buffer_slot;
		cache->offset = 0;
		cache->saved_errno = saved_errno;
		cache->error = error;
		cache->valid = true;
		return 1;
	}
	if (error)
	{
		printf("IDE %04X asynchronous write failed at %llu (%s)\n",
			ide->base, (unsigned long long)offset, strerror(saved_errno));
		ide->xfer_write_error = 1;
		return 0;
	}
	if (file)
	{
		file->offset = end;
		if (file->offset > file->size) file->size = file->offset;
	}
	return 1;
}

static int ide_queue_write(ide_config *ide, fileTYPE *file, uint64_t offset, uint32_t length)
{
	ide_io_worker *worker = ide_io_worker_for(ide);
	if (!worker->started || !file || !file->filp) return 0;

	pthread_mutex_lock(&worker->mutex);
	while (worker->pending)
		pthread_cond_wait(&worker->cond, &worker->mutex);
	if (worker->completed)
	{
		pthread_mutex_unlock(&worker->mutex);
		return 0;
	}

	worker->file = file;
	worker->buffer = ide_write_buf(ide);
	worker->fd = fileno(file->filp);
	worker->offset = offset;
	worker->length = length;
	worker->saved_errno = 0;
	worker->error = false;
	worker->job_type = IDE_IO_JOB_WRITE;
	worker->pending = true;
	pthread_cond_signal(&worker->cond);
	pthread_mutex_unlock(&worker->mutex);
	return 1;
}

static int ide_queue_read(fileTYPE *file, uint32_t lba, uint64_t file_lba, uint32_t sectors,
	ide_io_worker *worker, uint8_t slot)
{
	if (!worker->started || !file || !file->filp || file->zip || !sectors) return 0;

	pthread_mutex_lock(&worker->mutex);
	if (worker->pending || worker->completed)
	{
		pthread_mutex_unlock(&worker->mutex);
		return 0;
	}
	worker->file = file;
	worker->buffer = ide_rd_buf[worker->index][slot];
	worker->fd = fileno(file->filp);
	worker->offset = file_lba * 512;
	worker->length = sectors * 512;
	worker->read_lba = lba;
	worker->read_sectors = sectors;
	worker->buffer_slot = slot;
	worker->saved_errno = 0;
	worker->error = false;
	worker->job_type = IDE_IO_JOB_READ;
	worker->pending = true;
	pthread_cond_signal(&worker->cond);
	pthread_mutex_unlock(&worker->mutex);
	return 1;
}

static void ide_invalidate_read_cache(ide_config *ide)
{
	ide_read_cache_data[ide_channel(ide)].valid = false;
}

static int ide_take_read_cache(ide_config *ide, drive_t *drive, uint32_t lba, uint32_t sectors)
{
	ide_read_cache *cache = &ide_read_cache_data[ide_channel(ide)];
	if (!cache->valid) return 0;

	uint64_t cache_end = (uint64_t)cache->lba + cache->sectors;
	uint64_t request_end = (uint64_t)lba + sectors;
	bool hit = cache->file == drive->f && lba >= cache->lba && request_end <= cache_end;
	int saved_errno = cache->saved_errno;
	bool error = cache->error;
	uint8_t slot = cache->slot;
	if (!hit)
	{
		cache->valid = false;
		return 0;
	}
	uint32_t consumed = (lba - cache->lba) + sectors;
	if (error)
	{
		cache->valid = false;
		printf("IDE %04X asynchronous read failed at LBA %u (%s)\n",
			ide->base, lba, strerror(saved_errno));
		return -1;
	}

	ide_rd_active[ide_channel(ide)] = slot;
	ide_rd_active_offset[ide_channel(ide)] = cache->offset + (lba - cache->lba);
	cache->lba += consumed;
	cache->offset += consumed;
	cache->sectors -= consumed;
	cache->valid = cache->sectors != 0;
	return 1;
}

static void ide_schedule_read_ahead(ide_config *ide, drive_t *drive, uint32_t lba, uint32_t sectors)
{
	ide_io_worker *worker = ide_io_worker_for(ide);
	fileTYPE *file = drive->f;
	if (!file || !file->filp || file->zip || lba < drive->offset) return;

	uint64_t next_lba = (uint64_t)lba + sectors;
	ide_read_cache *cache = &ide_read_cache_data[ide_channel(ide)];
	if (cache->valid && cache->file == file && cache->lba == next_lba) return;
	if (next_lba > 0xFFFFFFFFULL || next_lba < drive->offset) return;
	uint64_t file_lba = next_lba - drive->offset;
	uint64_t available = file->size / 512;
	if (file_lba >= available) return;

	uint64_t remaining = available - file_lba;
	uint32_t ahead = (uint32_t)(remaining > IDE_CMD_MAX_SECTORS ? IDE_CMD_MAX_SECTORS : remaining);
	uint8_t slot = ide_rd_active[ide_channel(ide)] ^ 1;
	ide_invalidate_read_cache(ide);
	ide_queue_read(file, (uint32_t)next_lba, file_lba, ahead, worker, slot);
}

void ide_stop_io_workers()
{
	ide_drain_write(&ide_inst[0]);
	ide_drain_write(&ide_inst[1]);

	for (int i = 0; i < 2; i++)
	{
		ide_io_worker *worker = &ide_io_workers[i];
		if (!worker->started) continue;
		ide_wait_io_job(&ide_inst[i]);

		pthread_mutex_lock(&worker->mutex);
		while (worker->pending)
			pthread_cond_wait(&worker->cond, &worker->mutex);
		worker->quit = true;
		pthread_cond_signal(&worker->cond);
		pthread_mutex_unlock(&worker->mutex);

		pthread_join(worker->thread, 0);
		pthread_cond_destroy(&worker->cond);
		pthread_mutex_destroy(&worker->mutex);
		worker->started = false;
	}
}

static int readhdd(drive_t *drive, uint32_t lba, int cnt, uint8_t *buf)
{
	memset(buf, 0, (size_t)cnt * 512);

	uint32_t fake_cnt = 0;
	if (lba < drive->offset)
	{
		fake_cnt = drive->offset - lba;
		if (fake_cnt > (uint32_t)cnt) fake_cnt = cnt;
		if (!drive->type) fill_fake_rdb(drive, lba, fake_cnt, buf);
	}
	if (fake_cnt >= (uint32_t)cnt) return 1;

	uint32_t file_lba = lba + fake_cnt - drive->offset;
	return ide_pread(drive->f, buf + (size_t)fake_cnt * 512,
		(size_t)(cnt - fake_cnt) * 512, (uint64_t)file_lba * 512);
}

static int read_send_block(ide_config *ide)
{
	uint8_t *buf = ide_xfer_buf(ide);
	uint32_t cnt = ide->xfer_cnt;
	buf += (size_t)(ide->xfer_lba - ide->xfer_start_lba) * 512;

	ide->xfer_lba += cnt;
	ide->regs.sector_count -= cnt;
	put_lba(ide, ide->xfer_lba);

	ide->regs.io_size = cnt;
	ide->regs.status = ATA_STATUS_RDP | ATA_STATUS_RDY | ATA_STATUS_DRQ | ATA_STATUS_IRQ;
	if (!ide->regs.sector_count) ide->regs.status |= ATA_STATUS_END;

	if (ide->regs.io_fast)
	{
		ide_set_regs(ide);
		ide_send_data(buf, cnt * 256);
	}
	else
	{
		ide_send_data(buf, cnt * 256);
		ide->regs.status &= ~ATA_STATUS_RDP;
		ide_set_regs(ide);
	}

	if (!ide->regs.sector_count)
	{
		//ATA_STATUS_END will set ATA_STATUS_RDY at the end
		ide->state = IDE_STATE_IDLE;
		dbg2_printf("  finish\n");
		return 0;
	}

	cnt = ide->xfer_multi ? get_cnt(ide) : 1;
	ide->xfer_cnt = cnt;

	ide->state = IDE_STATE_WAIT_RD;
	return 1;
}

#define IDE_XFER_BUDGET_US 4000

static inline bool ide_xfer_budget_left(uint64_t start)
{
	return (ide_time_us() - start) < IDE_XFER_BUDGET_US;
}

static void read_continue(ide_config *ide)
{
	uint64_t start = ide_time_us();
	while (read_send_block(ide) && ide_xfer_budget_left(start) && ide_wait_req(ide) == 5) {}
}

static void process_read(ide_config *ide, int multi)
{
	uint32_t lba = get_lba(ide);

	dbg2_printf("  sector_count: %d\n", ide->regs.sector_count);

	uint32_t cnt = multi ? get_cnt(ide) : 1;
	uint32_t command_cnt = ide->regs.sector_count ? ide->regs.sector_count : IDE_CMD_MAX_SECTORS;
	ide->null = 0;
	int cached = ide_take_read_cache(ide, &ide->drive[ide->regs.drv], lba, command_cnt);
	if (!cached)
	{
		ide_rd_active[ide_channel(ide)] ^= 1;
		ide_rd_active_offset[ide_channel(ide)] = 0;
		if (readhdd(&ide->drive[ide->regs.drv], lba, command_cnt, ide_xfer_buf(ide)) <= 0)
			cached = -1;
	}
	if (cached < 0)
	{
		ide->state = IDE_STATE_IDLE;
		ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_ERR | ATA_STATUS_IRQ;
		ide->regs.error = ATA_ERR_UNC;
		ide_set_regs(ide);
		return;
	}

	ide->xfer_start_lba = lba;
	ide->xfer_lba = lba;
	ide->xfer_cnt = cnt;
	ide->xfer_multi = multi;

	ide_schedule_read_ahead(ide, &ide->drive[ide->regs.drv], lba, command_cnt);
	read_continue(ide);
}

static void write_request_block(ide_config *ide)
{
	uint32_t cnt = ide->xfer_multi ? get_cnt(ide) : 1;
	ide->xfer_cnt = cnt;

	ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_DRQ | ide->xfer_irq;
	ide->xfer_irq = ATA_STATUS_IRQ;

	ide->regs.io_size = cnt;
	ide_set_regs(ide);
	ide->state = IDE_STATE_WAIT_WR;
}

static int ide_flush_write(ide_config *ide)
{
	if (!ide_wait_io_job(ide)) return 0;
	if (!ide->xfer_write_len) return !ide->xfer_write_error;

	drive_t *drive = &ide->drive[ide->regs.drv];
	uint32_t length = ide->xfer_write_len;
	if (drive->f && (drive->f->mode & O_SYNC) != O_SYNC &&
		ide_queue_write(ide, drive->f, ide->xfer_write_off, length))
	{
		ide->xfer_write_len = 0;
		return 1;
	}

	ide->xfer_write_len = 0;
	if (!drive->f || !ide_pwrite(drive->f, ide_write_buf(ide), length, ide->xfer_write_off))
	{
		printf("IDE %04X write failed at %llu (%u bytes, %s)\n",
			ide->base, (unsigned long long)ide->xfer_write_off, length, strerror(errno));
		ide->xfer_write_error = 1;
		return 0;
	}
	return 1;
}

static int ide_drain_write(ide_config *ide)
{
	int ok = ide_flush_write(ide);
	return ide_wait_io_job(ide) && ok;
}

static void ide_buffer_write(ide_config *ide, const uint8_t *buf, uint32_t lba, uint32_t length)
{
	drive_t *drive = &ide->drive[ide->regs.drv];
	if (lba < drive->offset) return;

	uint64_t offset = (uint64_t)(lba - drive->offset) * 512;
	if (ide->xfer_write_len &&
		ide->xfer_write_off + ide->xfer_write_len != offset &&
		(!ide_flush_write(ide) || !ide_wait_io_job(ide)))
	{
		return;
	}
	if (!ide->xfer_write_len) ide->xfer_write_off = offset;
	if (ide->xfer_write_len + length > sizeof(ide_wr_buf[0]) &&
		(!ide_flush_write(ide) || !ide_wait_io_job(ide)))
		return;
	if (!ide->xfer_write_len) ide->xfer_write_off = offset;

	memcpy(ide_write_buf(ide) + ide->xfer_write_len, buf, length);
	ide->xfer_write_len += length;
}

static int write_recv_block(ide_config *ide)
{
	uint32_t cnt = ide->xfer_cnt;

	ide_recv_data(ide_buf, cnt * 256);

	if (ide->regs.cmd == 0xFA)
	{
		ide->regs.sector_count = 0;
		char* filename = user_io_make_filepath(HomeDir(), (char*)ide_buf);
		int drvnum = (ide->regs.head == 1) ? 0 : (ide->regs.head == 2) ? 1 : (ide->drive[ide->regs.drv].drvnum + 2);

		static const char* names[6] = { "fdd0", "fdd1", "ide00", "ide01", "ide10", "ide11" };
		printf("Request for new image for drive %s: %s\n", names[drvnum], filename);
		if(is_x86()) x86_set_image(drvnum, filename);
	}
	else
	{
		uint32_t lba = ide->xfer_lba;
		if (!ide->null && !ide->xfer_write_error) ide_buffer_write(ide, ide_buf, lba, cnt * 512);
		lba += cnt;
		ide->xfer_lba = lba;
		ide->regs.sector_count -= cnt;
		put_lba(ide, lba);
	}

	if (!ide->regs.sector_count)
	{
		ide_flush_write(ide);
		ide->state = IDE_STATE_IDLE;
		ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_IRQ;
		if (ide->xfer_write_error)
		{
			ide->regs.status |= ATA_STATUS_ERR;
			ide->regs.error = ATA_ERR_UNC;
		}
		ide_set_regs(ide);
		return 0;
	}

	write_request_block(ide);
	return 1;
}

static void write_continue(ide_config *ide)
{
	// Keep one PIO block per poll. Storage I/O is batched separately and must
	// not allow the FPGA handshake to run faster than a real transfer.
	if (ide_wait_req(ide) == 5) write_recv_block(ide);
}

static void process_write(ide_config *ide, int multi)
{
	uint32_t lba = get_lba(ide);

	ide_invalidate_read_cache(ide);
	ide->null = ide->regs.cmd == 0xFA;
	ide->xfer_write_off = 0;
	ide->xfer_write_len = 0;
	ide->xfer_write_error = 0;

	ide->xfer_lba = lba;
	ide->xfer_multi = multi;
	ide->xfer_irq = 0;

	write_request_block(ide);
	write_continue(ide);
}

static int handle_hdd(ide_config *ide)
{
	switch (ide->regs.cmd)
	{
	case 0xEC: // identify
		{
			uint8_t drv = ide->regs.drv;
			memset(&ide->regs, 0, sizeof(ide->regs));
			ide->regs.drv = drv;
		}
		ide->regs.io_size = 1;
		ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_DRQ | ATA_STATUS_IRQ | ATA_STATUS_END;
		ide_send_data(ide->drive[ide->regs.drv].id, 256);
		ide_set_regs(ide);
		break;

	case 0xC4: // read multiple
		process_read(ide, 1);
		break;

	case 0x20: // read with retry
	case 0x21: // read
		process_read(ide, 0);
		break;

	case 0xC5: // write multiple
		process_write(ide, 1);
		break;

	case 0x30: // write with retry
	case 0x31: // write
		process_write(ide, 0);
		break;

	case 0xFA: // mount image
		ide->regs.pkt_io_size = 256;
		process_write(ide, 0);
		break;

	case 0xC6: // set multople
		if (ide->regs.sector_count > ide_io_max_size)
		{
			return 1;
		}
		ide->drive[ide->regs.drv].spb = ide->regs.sector_count;
		dbg_printf("New block size: %d\n", ide->drive[ide->regs.drv].spb);
		ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_IRQ;
		ide_set_regs(ide);
		break;

	case 0x08: // reset (fail)
		dbg_printf("Reset command (08h) for HDD not supported\n");
		return 1;

	case 0x10 ... 0x1F: // recalibrate
		ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_IRQ;
		ide->regs.cylinder = 0;
		ide_set_regs(ide);
		break;

	case 0x40: // READ VERIFY
		dbg_printf("Received read verify command. Not implemented but returning OK.\n");
		ide->regs.error = 0;
		ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_DSC | ATA_STATUS_IRQ;
		ide_set_regs(ide);
		break;

	case 0x70: // seek
	case 0xE3: // standby immediate
		// These no-data commands complete immediately for image-backed disks.
		ide->regs.error = 0;
		ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_DSC | ATA_STATUS_IRQ;
		ide_set_regs(ide);
		break;

	case 0xE7: // flush cache
	case 0xEA: // flush cache extended
		{
			drive_t *drive = &ide->drive[ide->regs.drv];
			ide_drain_write(ide);
			int ok = !ide->xfer_write_error && drive->f && drive->f->filp;
			if (ok && fdatasync(fileno(drive->f->filp))) ok = 0;
			ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_IRQ;
			if (!ok)
			{
				ide->regs.status |= ATA_STATUS_ERR;
				ide->regs.error = ATA_ERR_UNC;
			}
			ide_set_regs(ide);
		}
		break;

	case 0x90: // execute device diagnostic
		// Return the ATA drive-0-passed diagnostic code. Some system BIOSes
		// require this command to succeed before registering the disk.
		ide->regs.error = 0x01;
		ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_DSC | ATA_STATUS_IRQ;
		ide_set_regs(ide);
		break;

	case 0x91: // initialize device parameters
		ide_set_geometry(&ide->drive[ide->regs.drv], ide->regs.sector_count, ide->regs.head + 1);
		ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_IRQ;
		ide_set_regs(ide);
		break;

	default:
		dbg_printf("(!) Unsupported command (%04X)\n", ide->base);
		dbg_print_regs(&ide->regs);
		return 1;
	}

	return 0;
}

void ide_io(int num, int req)
{
	ide_config *ide = &ide_inst[num];

	//printf("req: %d, disk: %d\n", req, num);

	if (req == 0) // no request
	{
		if (ide->state == IDE_STATE_RESET)
		{
			ide->state = IDE_STATE_IDLE;

			ide->regs.status = ATA_STATUS_RDY;
			ide_set_regs(ide);

			dbg_printf("IDE %04X reset finish\n", ide->base);
		}
	}
	else if (req == 4) // command
	{
		ide->state = IDE_STATE_IDLE;
		ide_get_regs(ide);
		ide->xfer_write_error = 0;
		if (!ide_wait_io_job(ide))
		{
			ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_ERR | ATA_STATUS_IRQ;
			ide->regs.error = ATA_ERR_UNC;
			ide_set_regs(ide);
			return;
		}

		dbg2_printf("IDE command: %02X (on %d)\n", ide->regs.cmd, ide->regs.drv);
		int err = 0;

		if(ide->regs.cmd == 0xFA) err = handle_hdd(ide);
		else if (ide->drive[ide->regs.drv].cd) err = cdrom_handle_cmd(ide);
		else if (!ide->drive[ide->regs.drv].present) err = 1;
		else err = handle_hdd(ide);

		if (err)
		{
			ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_ERR | ATA_STATUS_IRQ;
			ide->regs.error = ATA_ERR_ABRT;
			ide_set_regs(ide);
		}
	}
	else if (req == 5) // data request
	{
		dbg2_printf("IDE data request (on %d)\n", ide->regs.drv);
		if (ide->state == IDE_STATE_WAIT_RD)
		{
			read_continue(ide);
		}
		else if (ide->state == IDE_STATE_WAIT_WR)
		{
			write_recv_block(ide);
		}
		else if (ide->state == IDE_STATE_WAIT_PKT_CMD)
		{
			cdrom_handle_pkt(ide);
		}
		else if (ide->state == IDE_STATE_WAIT_PKT_RD)
		{
			if (ide->regs.pkt_cnt) cdrom_read(ide);
			// A successful data-phase completion must report GOOD, not UNIT ATTENTION.
			else cdrom_reply(ide, 0, 0, 0, false);
		}
		else if (ide->state == IDE_STATE_WAIT_PKT_MODE)
		{
			ide_recv_data(ide_buf, 256);
			printf("mode select data:\n");
			hexdump(ide_buf, ide->regs.cylinder);
			cdrom_mode_select(ide);
			cdrom_reply(ide, 0);
		}
		else
		{
			printf("(!) IDE unknown state!\n");
			ide->state = IDE_STATE_IDLE;
			ide->regs.status = ATA_STATUS_RDY | ATA_STATUS_ERR | ATA_STATUS_IRQ;
			ide->regs.error = ATA_ERR_ABRT;
			ide_set_regs(ide);
		}
	}
	else if (req == 6) // reset
	{
		ide_drain_write(ide);
		ide_invalidate_read_cache(ide);
		ide->xfer_write_error = 0;

		if (ide->state != IDE_STATE_RESET)
		{
			printf("IDE %04X reset start\n", ide->base);
		}

		ide->drive[0].playing = 0;
		ide->drive[0].paused = 0;
		ide->drive[1].playing = 0;
		ide->drive[1].paused = 0;

		ide_get_regs(ide);
		ide->regs.head = 0;
		// ATAPI and the PCAT-286 BIOS expect code 01h after a reset
		ide->regs.error = (ide->drive[ide->regs.drv].cd || is_pcat286()) ? 1 : 0;
		ide->regs.sector = 1;
		ide->regs.sector_count = 1;
		ide->regs.cylinder = (!ide->drive[ide->regs.drv].present) ? 0xFFFF : ide->drive[ide->regs.drv].cd ? 0xEB14 : 0x0000;
		if (ide->drive[ide->regs.drv].placeholder) ide->regs.cylinder = 0xEB14;
		ide->regs.status = ATA_STATUS_BSY;
		ide_set_regs(ide);

		ide->state = IDE_STATE_RESET;
	}
}

int ide_is_placeholder(int num)
{
	return ide_inst[num / 2].drive[num & 1].placeholder;
}

void ide_reset(uint8_t hotswap[4])
{
	ide_drain_write(&ide_inst[0]);
	ide_drain_write(&ide_inst[1]);
	ide_invalidate_read_cache(&ide_inst[0]);
	ide_invalidate_read_cache(&ide_inst[1]);
	ide_inst[0].xfer_write_error = 0;
	ide_inst[1].xfer_write_error = 0;

	ide_inst[0].drive[0].placeholder = 0;
	ide_inst[0].drive[1].placeholder = 0;
	ide_inst[1].drive[0].placeholder = 0;
	ide_inst[1].drive[1].placeholder = 0;

	ide_inst[0].drive[0].allow_placeholder = hotswap[0];
	ide_inst[0].drive[1].allow_placeholder = hotswap[1];
	ide_inst[1].drive[0].allow_placeholder = hotswap[2];
	ide_inst[1].drive[1].allow_placeholder = hotswap[3];


	ide_inst[0].drive[0].volume_r = 1.0f;
	ide_inst[0].drive[1].volume_r = 1.0f;
	ide_inst[1].drive[0].volume_r = 1.0f;
	ide_inst[1].drive[1].volume_r = 1.0f;

	ide_inst[0].drive[0].volume_l = 1.0f;
	ide_inst[0].drive[1].volume_l = 1.0f;
	ide_inst[1].drive[0].volume_l = 1.0f;
	ide_inst[1].drive[1].volume_l = 1.0f;

	ide_inst[0].drive[0].mcr_flag = false;
	ide_inst[0].drive[1].mcr_flag = false;
	ide_inst[1].drive[0].mcr_flag = false;
	ide_inst[1].drive[1].mcr_flag = false;
}

int ide_open(uint8_t unit, const char* filename)
{
	static fileTYPE hdd_file[4] = {};
	chs_t chs = {};
	ide_flush_image(&hdd_file[unit]);

	if (!is_minimig()
	    || ((minimig_config.ide_cfg & 1) && minimig_config.hardfile[unit].cfg))
	{
		printf("\nChecking HDD %d\n", unit);
		if (filename[0] && FileOpenEx(&hdd_file[unit], filename, FileCanWrite(filename) ? O_RDWR : O_RDONLY))
		{
			printf("file: \"%s\": ", hdd_file[unit].name);
			guess_geometry(&hdd_file[unit], &chs, is_minimig() && !strcasecmp(".hdf", filename + strlen(filename) - 4));
			printf("size: %llu (%llu MB)\n", hdd_file[unit].size, hdd_file[unit].size >> 20);
			printf("CHS: %u/%u/%u", chs.cylinders, chs.heads, chs.sectors);
			printf(" (%llu MB), ", ((((uint64_t)chs.cylinders) * chs.heads * chs.sectors) >> 11));
			printf("Offset: %d\n", chs.offset);

			int present = 0;
			int cd = 0;

			int len = strlen(filename);
			const char *ext = filename + len - 4;
			int vhd = (len > 4 && (!strcasecmp(ext, ".hdf") || (!strcasecmp(ext, ".vhd"))));

			if (!vhd)
			{
				const char *img_name = cdrom_parse(unit, filename);
				if (img_name) present = ide_img_mount(&hdd_file[unit], img_name, 0);
				if (present) cd = 1;
				else vhd = 1;
			}

			if (!present && vhd) present = ide_img_mount(&hdd_file[unit], filename, 1);
			ide_img_set(unit, present ? &hdd_file[unit] : 0, cd, chs.sectors, chs.heads, cd ? 0 : -chs.offset);
			if (present) return 1;
		}

		printf("HDD %d: not present\n", unit);
	}

	// close if opened earlier.
	{
		int port = (unit >> 1) & 1;
		int drv  = unit & 1;
		cdrom_close_chd(&ide_inst[port].drive[drv]);
	}
	ide_img_set(unit, 0, 0);
	FileClose(&hdd_file[unit]);
	return 0;
}
