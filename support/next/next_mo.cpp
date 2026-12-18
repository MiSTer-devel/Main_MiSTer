#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include "../../user_io.h"
#include "../../hardware.h"
#include "next_mo.h"
#include "next_rs.h"

static uint8_t ecc[NEXT_RS_DISK];
static uint8_t ecc_fail;
static uint8_t ecc_count;

static fileTYPE *mo_f;
static dev_t     mo_dev;
static ino_t     mo_ino;
static int       mo_fd_plus1;
static int       mo_raw;
static int       mo_ro;
static uint32_t  mo_sectors;
static int64_t   mo_rsec = -1;
static uint8_t   mo_rbuf[NEXT_RS_DISK];
static int64_t   mo_wsec = -1;
static int       mo_wdirty;
static unsigned long mo_wlast;
static uint8_t   mo_wbuf[NEXT_RS_DISK];

static const uint8_t *load_encoded(uint32_t sec)
{
	if (mo_rsec == (int64_t)sec) return mo_rbuf;
	memset(mo_rbuf, 0, sizeof(mo_rbuf));
	if (sec < mo_sectors && mo_f && mo_f->opened())
	{
		diskled_on();
		if (FileSeek(mo_f, (int64_t)sec * NEXT_RS_DATA, SEEK_SET))
			FileReadAdv(mo_f, mo_rbuf, NEXT_RS_DATA);
		next_rs_encode(mo_rbuf);
	}
	mo_rsec = (int64_t)sec;
	return mo_rbuf;
}

static int commit_wsec(uint32_t sec)
{
	if (mo_ro || !mo_wdirty || sec >= mo_sectors) return 0;
	struct stat64 st;
	int live_match = (mo_f && mo_f->filp && !fstat64(fileno(mo_f->filp), &st) &&
	                  st.st_dev == mo_dev && st.st_ino == mo_ino);
	if (!live_match && mo_fd_plus1 <= 0) return 0;
	int all_ff = 1;
	for (int i = 0; i < NEXT_MO_ECC_BYTES; i++)
		if (mo_wbuf[i] != 0xFF) { all_ff = 0; break; }
	uint8_t dec[NEXT_RS_DISK];
	if (all_ff)
	{
		memset(dec, 0, NEXT_RS_DATA);
	}
	else
	{
		memcpy(dec, mo_wbuf, NEXT_MO_ECC_BYTES);
		if (next_rs_decode(dec) < 0) return 0;
	}
	diskled_on();
	if (live_match)
	{
		if (FileSeek(mo_f, (int64_t)sec * NEXT_RS_DATA, SEEK_SET))
			FileWriteAdv(mo_f, dec, NEXT_RS_DATA);
	}
	else
	{
		(void)pwrite64(mo_fd_plus1 - 1, dec, NEXT_RS_DATA, (off64_t)sec * NEXT_RS_DATA);
	}
	if (mo_rsec == (int64_t)sec) mo_rsec = -1;
	return 1;
}

void next_mo_unmount(void)
{
	if (mo_wsec >= 0 && mo_wdirty) commit_wsec((uint32_t)mo_wsec);
	if (mo_fd_plus1 > 0)
	{
		close(mo_fd_plus1 - 1);
		mo_fd_plus1 = 0;
	}
	mo_f = 0;
	mo_dev = 0;
	mo_ino = 0;
	mo_raw = 0;
	mo_ro = 0;
	mo_sectors = 0;
	mo_rsec = -1;
	mo_wsec = -1;
	mo_wdirty = 0;
	mo_wlast = 0;
}

void next_mo_poll(void)
{
	if (mo_wsec >= 0 && mo_wdirty && (long)(GetTimer(0) - mo_wlast) >= 50)
	{
		commit_wsec((uint32_t)mo_wsec);
		mo_wsec = -1;
		mo_wdirty = 0;
	}
}

static int detect_raw_mo(const char *name, fileTYPE *f)
{
	if ((f->size % NEXT_RS_DATA) != 0) return 0;
	if ((f->size % NEXT_MO_ECC_BYTES) != 0) return 1;

	uint8_t probe[NEXT_RS_DISK];
	int64_t blocks = f->size / NEXT_MO_ECC_BYTES;
	int64_t limit = (blocks < 32) ? blocks : 32;
	for (int64_t b = 0; b < limit; b++)
	{
		if (!FileSeek(f, b * NEXT_MO_ECC_BYTES, SEEK_SET)) break;
		if (FileReadAdv(f, probe, NEXT_MO_ECC_BYTES) != NEXT_MO_ECC_BYTES) break;
		int nz = 0, nff = 0;
		for (int i = 0; i < NEXT_MO_ECC_BYTES; i++)
		{
			if (probe[i] != 0x00) nz = 1;
			if (probe[i] != 0xFF) nff = 1;
		}
		if (nz && nff)
		{
			FileSeek(f, 0, SEEK_SET);
			return next_rs_decode(probe) < 0;
		}
	}
	FileSeek(f, 0, SEEK_SET);
	if (name)
	{
		size_t n = strlen(name);
		if (n >= 3 && !strcasecmp(name + n - 3, ".od")) return 1;
	}
	return 0;
}

void next_mo_mount(const char *name, fileTYPE *f, int writable)
{
	next_mo_unmount();
	if (!f || f->size <= 0) return;
	if (detect_raw_mo(name, f))
	{
		mo_f = f;
		mo_raw = 1;
		mo_ro = !writable;
		if (f->filp)
		{
			struct stat64 st;
			int raw_fd = fileno(f->filp);
			if (raw_fd >= 0 && !fstat64(raw_fd, &st))
			{
				mo_dev = st.st_dev;
				mo_ino = st.st_ino;
				if (writable)
				{
					int dfd = dup(raw_fd);
					if (dfd >= 0)
					{
						fcntl(dfd, F_SETFD, FD_CLOEXEC);
						mo_fd_plus1 = dfd + 1;
					}
				}
			}
		}
		mo_sectors = (uint32_t)(f->size / NEXT_RS_DATA);
		f->size = (int64_t)mo_sectors * NEXT_MO_ECC_BYTES;
	}
}

int next_mo_raw_active(void)
{
	return mo_raw && mo_f && mo_f->opened();
}

void next_mo_read(uint64_t lba, uint8_t *buf, int sz)
{
	memset(buf, 0, (size_t)sz);
	if (!next_mo_raw_active() || sz <= 0) return;
	uint64_t voff = lba * 512ULL;
	uint64_t vend = (uint64_t)mo_sectors * NEXT_MO_ECC_BYTES;
	int pos = 0;
	while (pos < sz && voff < vend)
	{
		uint32_t sec  = (uint32_t)(voff / NEXT_MO_ECC_BYTES);
		uint32_t soff = (uint32_t)(voff % NEXT_MO_ECC_BYTES);
		uint32_t take = NEXT_MO_ECC_BYTES - soff;
		if ((int)take > sz - pos) take = (uint32_t)(sz - pos);
		const uint8_t *src = (mo_wsec == (int64_t)sec) ? mo_wbuf : load_encoded(sec);
		memcpy(buf + pos, src + soff, take);
		pos  += (int)take;
		voff += take;
	}
}

void next_mo_write(uint64_t lba, const uint8_t *buf, int sz)
{
	if (!next_mo_raw_active() || mo_ro || sz <= 0) return;
	uint64_t voff = lba * 512ULL;
	uint64_t vend = (uint64_t)mo_sectors * NEXT_MO_ECC_BYTES;
	int pos = 0;
	while (pos < sz && voff < vend)
	{
		uint32_t sec  = (uint32_t)(voff / NEXT_MO_ECC_BYTES);
		uint32_t soff = (uint32_t)(voff % NEXT_MO_ECC_BYTES);
		uint32_t take = NEXT_MO_ECC_BYTES - soff;
		if ((int)take > sz - pos) take = (uint32_t)(sz - pos);

		const uint8_t *cur = (mo_wsec == (int64_t)sec) ? mo_wbuf : load_encoded(sec);
		if (memcmp(cur + soff, buf + pos, take) != 0)
		{
			if (mo_wsec != (int64_t)sec)
			{
				if (mo_wsec >= 0 && mo_wdirty) commit_wsec((uint32_t)mo_wsec);
				memcpy(mo_wbuf, load_encoded(sec), NEXT_MO_ECC_BYTES);
				mo_wsec = (int64_t)sec;
				mo_wdirty = 0;
			}
			memcpy(mo_wbuf + soff, buf + pos, take);
			mo_wdirty = 1;
			mo_wlast = GetTimer(0);
		}
		if (mo_wsec == (int64_t)sec && (soff + take) == NEXT_MO_ECC_BYTES)
		{
			if (commit_wsec(sec))
			{
				mo_wsec = -1;
				mo_wdirty = 0;
			}
		}
		pos  += (int)take;
		voff += take;
	}
}

void next_mo_command(uint32_t lba, const uint8_t *buf, int sz)
{
	if (sz < NEXT_MO_ECC_BYTES) return;
	unsigned op = (lba >> 8) & 0xFF;
	memcpy(ecc, buf, NEXT_MO_ECC_BYTES);
	ecc_fail = 0;
	ecc_count = 0;
	if (op == NEXT_MO_ECC_ENCODE) next_rs_encode(ecc);
	else if (op == NEXT_MO_ECC_DECODE)
	{
		int e = next_rs_decode(ecc);
		if (e < 0) ecc_fail = 1;
		else ecc_count = (uint8_t)((e > 255) ? 255 : e);
	}
}

void next_mo_fill(uint32_t lba, uint8_t *buf, int sz)
{
	memset(buf, 0, sz);
	if (sz < NEXT_MO_ECC_COUNT + 1) return;
	if ((lba & 0xFF000000u) != NEXT_MO_ECC_BLK) return;
	memcpy(buf, ecc, NEXT_MO_ECC_BYTES);
	buf[NEXT_MO_ECC_FAIL]  = ecc_fail;
	buf[NEXT_MO_ECC_COUNT] = ecc_count;
}
