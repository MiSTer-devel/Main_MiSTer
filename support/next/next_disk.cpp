#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include "../../hardware.h"
#include "../../file_io.h"
#include "../../user_io.h"
#include "../../spi.h"
#include "next_scsi.h"
#include "next_disk.h"

#define BLKSZ    512
#define SLOTS    NEXT_DISK_SLOTS
#define RUN_MAX  (64 * 1024)
#define RUNS     8
#define IDLE_MS  20
#define AGE_MS   500

struct run { uint64_t off; uint32_t len; unsigned long born, last; uint8_t data[RUN_MAX]; };

struct slot
{
	run           *runs;
	int            pending;
	unsigned long  last;
	fileTYPE      *f;
	dev_t          dev;
	ino_t          ino;
	int            fd_plus1;
	char           path[1024];
};

static slot slots[SLOTS];
static int  pending;

static void flush_run(int disk, run *r)
{
	slot *s = &slots[disk];
	uint32_t len = r->len;
	if (!len) return;
	r->len = 0;
	s->pending--;
	pending--;
	diskled_on();

	int ok = 0;
	struct stat64 st;
	if (s->f && s->f->filp && !fstat64(fileno(s->f->filp), &st) && st.st_dev == s->dev && st.st_ino == s->ino)
	{
		ok = FileSeek(s->f, r->off, SEEK_SET) && FileWriteAdv(s->f, r->data, len) == (int)len;
	}
	else if (s->fd_plus1 > 0)
	{
		ok = pwrite64(s->fd_plus1 - 1, r->data, len, (off64_t)r->off) == (ssize_t)len;
	}
	else if (s->path[0])
	{
		int fd = open(s->path, O_WRONLY | O_SYNC | O_CLOEXEC);
		ok = fd >= 0 && pwrite64(fd, r->data, len, (off64_t)r->off) == (ssize_t)len;
		if (fd >= 0) close(fd);
	}
	if (!ok) printf("next_disk: write %u @ %llu to %s failed\n", len, (unsigned long long)r->off, s->path);
	if (!s->pending && s->fd_plus1 > 0)
	{
		close(s->fd_plus1 - 1);
		s->fd_plus1 = 0;
	}
}

static void flush_overlap(int disk, uint64_t off, uint64_t len, run *keep)
{
	if (!slots[disk].pending) return;
	for (int i = 0; i < RUNS; i++)
	{
		run *r = &slots[disk].runs[i];
		if (r != keep && r->len && off < r->off + r->len && r->off < off + len) flush_run(disk, r);
	}
}

void next_disk_flush(int disk)
{
	if (disk < 0 || disk >= SLOTS) return;
	while (slots[disk].pending)
	{
		run *lo = 0;
		for (int i = 0; i < RUNS; i++)
		{
			run *r = &slots[disk].runs[i];
			if (r->len && (!lo || r->off < lo->off)) lo = r;
		}
		flush_run(disk, lo);
	}
}

void next_disk_poll(void)
{
	if (!pending) return;

	unsigned long now = GetTimer(0);
	for (int d = 0; d < SLOTS; d++)
	{
		slot *s = &slots[d];
		if (!s->pending) continue;
		if (now - s->last >= IDLE_MS)
		{
			next_disk_flush(d);
			continue;
		}
		for (int i = 0; i < RUNS; i++)
			if (s->runs[i].len && now - s->runs[i].born >= AGE_MS) flush_run(d, &s->runs[i]);
	}
}

static int can_buffer(int disk, fileTYPE *f, uint64_t off, int sz)
{
	slot *s = &slots[disk];
	uint64_t cap = next_unit_bytes((unsigned)disk);
	if (!cap) cap = (uint64_t)f->size;
	if (!f->filp || f->type == 2 || (f->mode & O_ACCMODE) == O_RDONLY) return 0;
	if (sz <= 0 || sz > RUN_MAX || off + (uint64_t)sz > cap) return 0;

	if (!s->runs && !(s->runs = (run*)calloc(RUNS, sizeof(run)))) return 0;

	struct stat64 st;
	int raw_fd = fileno(f->filp);
	if (raw_fd < 0 || fstat64(raw_fd, &st)) return 0;

	if (s->pending && (st.st_dev != s->dev || st.st_ino != s->ino))
		next_disk_flush(disk);

	if (!s->pending)
	{
		if (s->fd_plus1 > 0)
		{
			close(s->fd_plus1 - 1);
			s->fd_plus1 = 0;
		}
		int dfd = dup(raw_fd);
		if (dfd >= 0)
		{
			fcntl(dfd, F_SETFD, FD_CLOEXEC);
			s->fd_plus1 = dfd + 1;
		}
		s->f = f;
		s->dev = st.st_dev;
		s->ino = st.st_ino;
		snprintf(s->path, sizeof(s->path), "%s", f->path);
	}
	return 1;
}

static void stage(int disk, uint64_t off, const uint8_t *data, uint32_t sz)
{
	slot *s = &slots[disk];
	unsigned long now = GetTimer(0);
	run *free_r = 0, *lru = 0;

	s->last = now;
	for (int i = 0; i < RUNS; i++)
	{
		run *r = &s->runs[i];
		if (!r->len)
		{
			if (!free_r) free_r = r;
			continue;
		}
		if (off >= r->off && off + sz <= r->off + r->len)
		{
			memcpy(r->data + (off - r->off), data, sz);
			r->last = now;
			return;
		}
		if (off == r->off + r->len && r->len + sz <= RUN_MAX)
		{
			flush_overlap(disk, off, sz, r);
			memcpy(r->data + r->len, data, sz);
			r->len += sz;
			r->last = now;
			if (r->len == RUN_MAX) flush_run(disk, r);
			return;
		}
		if (!lru || r->last < lru->last) lru = r;
	}

	flush_overlap(disk, off, sz, 0);
	if (!free_r)
	{
		for (int i = 0; i < RUNS; i++) if (!s->runs[i].len) { free_r = &s->runs[i]; break; }
		if (!free_r) { flush_run(disk, lru); free_r = lru; }
	}
	free_r->off = off;
	free_r->len = sz;
	free_r->born = free_r->last = now;
	memcpy(free_r->data, data, sz);
	s->pending++;
	pending++;
	if (free_r->len == RUN_MAX) flush_run(disk, free_r);
}

int next_disk_service(int disk, fileTYPE *f, int op, uint64_t lba, int sz, int ack)
{
	static uint8_t buf[UIO_BUFFER_SIZE];

	if (disk < 0 || disk >= SLOTS || !op || !is_next()) return 0;

	uint64_t off = lba * BLKSZ;
	if (op != 2)
	{
		flush_overlap(disk, off, (uint64_t)sz + 2ULL * UIO_BUFFER_SIZE, 0);
		return 0;
	}

	if (sz > (int)sizeof(buf) || !can_buffer(disk, f, off, sz))
	{
		next_disk_flush(disk);
		return 0;
	}

	EnableIO();
	spi_w(UIO_SECTOR_WR | ack);
	spi_block_read(buf, user_io_get_width(), sz);
	DisableIO();

	diskled_on();
	user_io_bufferinvalidate(disk);
	stage(disk, off, buf, (uint32_t)sz);
	return 1;
}
