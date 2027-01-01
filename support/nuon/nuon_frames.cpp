#include "nuon_frames.h"
#include <string.h>

static uint8_t bcd(uint32_t v)
{
	v %= 100U;
	return (uint8_t)(((v / 10U) << 4) | (v % 10U));
}

// CRC tables, built on first use
static uint32_t g_dvd_crc[256];      // x^32 + x^31 + x^4 + 1, MSB first
static uint32_t g_cd_crc[256];       // 0xD8018001 reflected, LSB first

static void build_tables()
{
	if (g_dvd_crc[1]) return;
	for (uint32_t i = 0; i < 256; i++)
	{
		uint32_t d = i << 24, c = i;
		for (int b = 0; b < 8; b++)
		{
			d = (d << 1) ^ ((d & 0x80000000U) ? 0x80000011U : 0U);
			c = (c >> 1) ^ ((c & 1U) ? 0xD8018001U : 0U);
		}
		g_dvd_crc[i] = d;
		g_cd_crc[i] = c;
	}
}

// ID error detection: Reed-Solomon (6,4) over GF(2^8), polynomial 0x11D
static uint16_t dvd_ied(const uint8_t id[4])
{
	uint8_t r0 = 0, r1 = 0;
	for (int i = 0; i < 4; i++)
	{
		uint8_t f = (uint8_t)(id[i] ^ r0);
		uint8_t f2 = (uint8_t)((f << 1) ^ ((f & 0x80) ? 0x1D : 0));
		r0 = (uint8_t)(r1 ^ f2 ^ f);
		r1 = f2;
	}
	return (uint16_t)((r0 << 8) | r1);
}

static void put24(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 16);
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)v;
}

void nuon_dvd_frame(uint8_t out[NUON_DVD_FRAME], uint32_t psn, uint32_t sectors,
                    nuon_read2048_fn read, void *ctx)
{
	build_tables();
	memset(out, 0, NUON_DVD_FRAME);
	psn &= 0xFFFFFFU;

	const bool in_data = psn >= NUON_PSN_DATA && psn - NUON_PSN_DATA < sectors;
	const uint8_t area = (psn < NUON_PSN_DATA) ? 1 : in_data ? 0 : 2;     // lead-in, data, lead-out

	out[0] = (uint8_t)(area << 2);
	put24(out + 1, psn);
	uint16_t ied = dvd_ied(out);
	out[4] = (uint8_t)(ied >> 8);
	out[5] = (uint8_t)ied;

	uint8_t *data = out + 12;             // 6..11: copyright management, all zero
	if (in_data)
	{
		read(ctx, psn - NUON_PSN_DATA, data);
	}
	else if (sectors && psn >= 0x02F200U && psn <= 0x02FDFFU && !(psn & 15U))
	{
		// Control data zone: physical format information
		data[0] = 0x01;                   // DVD-ROM, version 1
		data[1] = 0x02;                   // 120 mm, 10.08 Mbit/s
		data[2] = 0x01;                   // one layer
		put24(data + 5, NUON_PSN_DATA);
		put24(data + 9, NUON_PSN_DATA + sectors - 1U);
	}

	uint32_t crc = 0;
	for (int i = 0; i < NUON_DVD_FRAME - 4; i++) crc = (crc << 8) ^ g_dvd_crc[(crc >> 24) ^ out[i]];
	out[2060] = (uint8_t)(crc >> 24);
	out[2061] = (uint8_t)(crc >> 16);
	out[2062] = (uint8_t)(crc >> 8);
	out[2063] = (uint8_t)crc;
}

void nuon_cd_frame(uint8_t out[NUON_CD_FRAME], uint32_t abs_frame, bool mode2, const uint8_t *payload, uint32_t payload_size)
{
	build_tables();
	memset(out, 0, NUON_CD_FRAME);
	memset(out + 1, 0xFF, 10);
	out[12] = bcd(abs_frame / 4500U);
	out[13] = bcd((abs_frame / 75U) % 60U);
	out[14] = bcd(abs_frame % 75U);
	out[15] = mode2 ? 0x02 : 0x01;

	if (payload && payload_size) memcpy(out + (payload_size == 2324 ? 24 : 16), payload, payload_size);
	if (!mode2 && payload_size <= 2048)
	{
		uint32_t crc = 0;
		for (int i = 0; i < 2064; i++) crc = (crc >> 8) ^ g_cd_crc[(crc ^ out[i]) & 0xFF];
		out[2064] = (uint8_t)crc;
		out[2065] = (uint8_t)(crc >> 8);
		out[2066] = (uint8_t)(crc >> 16);
		out[2067] = (uint8_t)(crc >> 24);
	}
}
