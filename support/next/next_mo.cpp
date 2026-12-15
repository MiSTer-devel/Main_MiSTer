#include <string.h>
#include "../../user_io.h"
#include "../../hardware.h"
#include "next_mo.h"
#include "next_rs.h"

static uint8_t ecc[NEXT_RS_DISK];
static uint8_t ecc_fail;
static uint8_t ecc_count;

static fileTYPE *mo_f;
static int       mo_raw;
static int       mo_ro;
static uint32_t  mo_sectors;
static int64_t   mo_rsec = -1;
static uint8_t   mo_rbuf[NEXT_RS_DISK];
static int64_t   mo_wsec = -1;
static int       mo_wdirty;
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

static void commit_wsec(uint32_t sec)
{
	if (mo_ro || !mo_wdirty || sec >= mo_sectors || !mo_f || !mo_f->opened()) return;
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
		if (next_rs_decode(dec) < 0) return;
	}
	diskled_on();
	if (FileSeek(mo_f, (int64_t)sec * NEXT_RS_DATA, SEEK_SET))
		FileWriteAdv(mo_f, dec, NEXT_RS_DATA);
	if (mo_rsec == (int64_t)sec) mo_rsec = -1;
}

void next_mo_unmount(void)
{
	if (mo_wsec >= 0 && mo_wdirty) commit_wsec((uint32_t)mo_wsec);
	mo_f = 0;
	mo_raw = 0;
	mo_ro = 0;
	mo_sectors = 0;
	mo_rsec = -1;
	mo_wsec = -1;
	mo_wdirty = 0;
}

void next_mo_mount(fileTYPE *f, int writable)
{
	next_mo_unmount();
	if (!f || f->size <= 0) return;
	if ((f->size % NEXT_MO_ECC_BYTES) != 0 && (f->size % NEXT_RS_DATA) == 0)
	{
		mo_f = f;
		mo_raw = 1;
		mo_ro = !writable;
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
		}
		if (mo_wsec == (int64_t)sec && (soff + take) == NEXT_MO_ECC_BYTES)
		{
			commit_wsec(sec);
			mo_wsec = -1;
			mo_wdirty = 0;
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
