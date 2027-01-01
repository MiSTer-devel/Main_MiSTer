#include <cmath>
#include <cstring>
#include <stdint.h>

#include "nuon.h"

namespace {

// ROM offsets of the generic tables (architecture manual, "MPE 0 Local ROM memory map")
static const uint32_t ROM_RECIP = 0x0000; // [128]: 1 / x, x = 0.5 + (i + 0.5) / 256, 2.29 to 8 fraction bits
static const uint32_t ROM_SINE  = 0x0200; // [257]: sin(i / 1024 turn), 1.31 to 9 fraction bits
static const uint32_t ROM_RSQRT = 0x0604; // [192]: 1 / sqrt(x), x = 0.25 + (i + 0.5) / 256, 2.29 to 8 fraction bits

// ROM offsets of the AC-3 tables (Q31 with 24 bits kept, rounded toward zero)
static const uint32_t ROM_AC3_FFT          = 0x0940;
static const uint32_t ROM_AC3_TWIDDLE_512  = 0x0A40;
static const uint32_t ROM_AC3_TWIDDLE_256  = 0x0E40;
static const uint32_t ROM_AC3_WINDOW       = 0x1040;
static const uint32_t ROM_AC3_MANT_BAP1    = 0x1440;
static const uint32_t ROM_AC3_MANT_BAP2    = 0x1584;
static const uint32_t ROM_AC3_MANT_BAP3    = 0x1B60;
static const uint32_t ROM_AC3_MANT_BAP4    = 0x1B7C;
static const uint32_t ROM_AC3_MANT_BAP5    = 0x1F44;
static const uint32_t ROM_AC3_LATAB        = 0x1F80;
static const uint32_t ROM_AC3_FASTDEC      = 0x22CC;
static const uint32_t ROM_AC3_SLOWDEC      = 0x22DC;
static const uint32_t ROM_AC3_FASTGAIN     = 0x22EC;
static const uint32_t ROM_AC3_SLOWGAIN     = 0x230C;
static const uint32_t ROM_AC3_DBPB         = 0x231C;
static const uint32_t ROM_AC3_FLOOR        = 0x232C;
static const uint32_t ROM_AC3_DELTA        = 0x234C;
static const uint32_t ROM_AC3_HTH          = 0x236C;
static const uint32_t ROM_AC3_BNDTAB       = 0x25C4;
static const uint32_t ROM_AC3_BNDSZ        = 0x2690;
static const uint32_t ROM_AC3_CPL_BAND     = 0x275C;
static const uint32_t ROM_AC3_BAPTAB       = 0x279C;
static const uint32_t ROM_AC3_MANT_BITS    = 0x289C;
static const uint32_t ROM_AC3_CHANNEL_SLOT = 0x28DC;
static const uint32_t ROM_AC3_FRAME_SIZE   = 0x299C;
static const uint32_t ROM_AC3_CRC          = 0x2B64;
static const uint32_t ROM_AC3_SIXTHS       = 0x2F64;
static const uint32_t ROM_AC3_REMATRIX     = 0x2F7C;
static const uint32_t ROM_AC3_ACMOD        = 0x2F90;
static const uint32_t ROM_AC3_CLEV         = 0x2FB0;
static const uint32_t ROM_AC3_SLEV         = 0x2FC0;
static const uint32_t ROM_AC3_GROUP_OFFSET = 0x2FD0;
static const uint32_t ROM_AC3_GROUP_RECIP  = 0x2FDC;

// MPEG audio tables (ISO/IEC 11172-3 and 13818-3 Layers I and II), $2FF0-$3DAF
static const uint32_t ROM_MPA              = 0x2FF0;
static const uint32_t ROM_MPA_QUANT_BITS   = 0x2FF0;
static const uint32_t ROM_MPA_QUANT_D      = 0x3038;
static const uint32_t ROM_MPA_QUANT_C      = 0x3080;
static const uint32_t ROM_MPA_GROUP_RECIP  = 0x30C8;
static const uint32_t ROM_MPA_GROUP_LEVELS = 0x30D8;
static const uint32_t ROM_MPA_ALLOC        = 0x30E8;
static const uint32_t ROM_MPA_TABLE_SELECT = 0x334C;
static const uint32_t ROM_MPA_FRAME_BITS   = 0x338C;
static const uint32_t ROM_MPA_SCALEFACTOR  = 0x368C;
static const uint32_t ROM_MPA_COS          = 0x3790;
static const uint32_t ROM_MPA_WINDOW       = 0x3990;

static const double PI = 3.14159265358979323846;

static inline void put_be32(uint8_t *rom, uint32_t offset, uint32_t value)
{
	rom[offset + 0] = (uint8_t)(value >> 24);
	rom[offset + 1] = (uint8_t)(value >> 16);
	rom[offset + 2] = (uint8_t)(value >> 8);
	rom[offset + 3] = (uint8_t)value;
}

static inline uint32_t q23_to_q31(double value)
{
	const double scaled = std::trunc(value * 8388608.0);
	return (uint32_t)((int32_t)((scaled >= 8388607.0) ? 8388607.0 : scaled) * 256);
}

static void build_generic_tables(uint8_t *rom)
{
	for (uint32_t i = 0; i < 128; i++)
		put_be32(rom, ROM_RECIP + i * 4, (uint32_t)std::floor(256.0 / (0.5 + (i + 0.5) / 256.0) + 0.5) << 21);
	for (uint32_t i = 0; i <= 256; i++)
		put_be32(rom, ROM_SINE + i * 4, (uint32_t)std::floor(std::sin(PI / 2.0 * i / 256.0) * 512.0 + 0.5) << 22);
	for (uint32_t i = 0; i < 192; i++)
		put_be32(rom, ROM_RSQRT + i * 4, (uint32_t)std::floor(256.0 / std::sqrt(0.25 + (i + 0.5) / 256.0) + 0.5) << 21);
}

static uint32_t bit_reverse(uint32_t value, uint32_t bits)
{
	uint32_t result = 0;
	for (uint32_t i = 0; i < bits; i++, value >>= 1)
		result = (result << 1) | (value & 1);
	return result;
}

static void build_fft_twiddles(uint8_t *rom)
{
	for (uint32_t i = 0; i < 32; i++)
	{
		const double angle = 2.0 * PI * bit_reverse(i, 8) / 1024.0;
		put_be32(rom, ROM_AC3_FFT + i * 8, q23_to_q31(-std::cos(angle)));
		put_be32(rom, ROM_AC3_FFT + i * 8 + 4, q23_to_q31(-std::sin(angle)));
	}
}

static void build_imdct_twiddles(uint8_t *rom, uint32_t offset, uint32_t n)
{
	for (uint32_t k = 0; k < n / 4; k++)
	{
		const double angle = 2.0 * PI * (8 * k + 1) / (8.0 * n);
		put_be32(rom, offset + k * 8, q23_to_q31(-std::cos(angle)));
		put_be32(rom, offset + k * 8 + 4, q23_to_q31(-std::sin(angle)));
	}
}

static void build_kbd_window(uint8_t *rom)
{
	double w[257], sum[257];
	for (uint32_t n = 0; n <= 256; n++)
	{
		const double r = 4.0 * n / 512.0 - 1.0;
		const double x = PI * 5.0 * std::sqrt(1.0 - r * r) / 2.0;
		double term = 1.0, i0 = 1.0;
		for (uint32_t k = 1; k < 60; k++)
		{
			term *= (x / k) * (x / k);
			i0 += term;
		}
		w[n] = i0;
	}
	sum[0] = 0.0;
	for (uint32_t n = 0; n < 256; n++)
		sum[n + 1] = sum[n] + w[n];
	for (uint32_t n = 0; n < 256; n++)
		put_be32(rom, ROM_AC3_WINDOW + n * 4, q23_to_q31(std::sqrt(sum[n + 1] / sum[256])));
}

static inline double sym_level(uint32_t m, uint32_t levels)
{
	return (double)(2 * (int32_t)m - (int32_t)(levels - 1)) / (double)levels;
}

static void build_mantissas(uint8_t *rom)
{
	for (uint32_t code = 0; code < 27; code++)
	{
		put_be32(rom, ROM_AC3_MANT_BAP1 + code * 12, q23_to_q31(sym_level(code / 9, 3)));
		put_be32(rom, ROM_AC3_MANT_BAP1 + code * 12 + 4, q23_to_q31(sym_level(code % 3, 3)));
		put_be32(rom, ROM_AC3_MANT_BAP1 + code * 12 + 8, q23_to_q31(sym_level((code / 3) % 3, 3)));
	}
	for (uint32_t code = 0; code < 125; code++)
	{
		put_be32(rom, ROM_AC3_MANT_BAP2 + code * 12, q23_to_q31(sym_level(code / 25, 5)));
		put_be32(rom, ROM_AC3_MANT_BAP2 + code * 12 + 4, q23_to_q31(sym_level(code % 5, 5)));
		put_be32(rom, ROM_AC3_MANT_BAP2 + code * 12 + 8, q23_to_q31(sym_level((code / 5) % 5, 5)));
	}
	for (uint32_t code = 0; code < 7; code++)
		put_be32(rom, ROM_AC3_MANT_BAP3 + code * 4, q23_to_q31(sym_level(code, 7)));
	for (uint32_t code = 0; code < 121; code++)
	{
		put_be32(rom, ROM_AC3_MANT_BAP4 + code * 8, q23_to_q31(sym_level(code / 11, 11)));
		put_be32(rom, ROM_AC3_MANT_BAP4 + code * 8 + 4, q23_to_q31(sym_level(code % 11, 11)));
	}
	for (uint32_t code = 0; code < 15; code++)
		put_be32(rom, ROM_AC3_MANT_BAP5 + code * 4, q23_to_q31(sym_level(code, 15)));

	static const uint8_t bits[16] = { 0, 5, 7, 3, 7, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14, 16 };
	for (uint32_t bap = 0; bap < 16; bap++)
		put_be32(rom, ROM_AC3_MANT_BITS + bap * 4, bits[bap]);
}

static void build_bit_allocation(uint8_t *rom)
{
	static const uint8_t band_start[51] = {
		0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
		16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 31, 34, 37,
		40, 43, 46, 49, 55, 61, 67, 73, 79, 85, 97, 109, 121, 133, 157, 181,
		205, 229, 253
	};
	static const uint8_t log_add[211] = {
		0x40, 0x3F, 0x3E, 0x3D, 0x3C, 0x3B, 0x3A, 0x39, 0x38, 0x37, 0x36, 0x35, 0x34, 0x34, 0x33, 0x32, 0x31, 0x30, 0x2F, 0x2F,
		0x2E, 0x2D, 0x2C, 0x2C, 0x2B, 0x2A, 0x29, 0x29, 0x28, 0x27, 0x26, 0x26, 0x25, 0x24, 0x24, 0x23, 0x23, 0x22, 0x21, 0x21,
		0x20, 0x20, 0x1F, 0x1E, 0x1E, 0x1D, 0x1D, 0x1C, 0x1C, 0x1B, 0x1B, 0x1A, 0x1A, 0x19, 0x19, 0x18, 0x18, 0x17, 0x17, 0x16,
		0x16, 0x15, 0x15, 0x15, 0x14, 0x14, 0x13, 0x13, 0x13, 0x12, 0x12, 0x12, 0x11, 0x11, 0x11, 0x10, 0x10, 0x10, 0x0F, 0x0F,
		0x0F, 0x0E, 0x0E, 0x0E, 0x0D, 0x0D, 0x0D, 0x0D, 0x0C, 0x0C, 0x0C, 0x0C, 0x0B, 0x0B, 0x0B, 0x0B, 0x0A, 0x0A, 0x0A, 0x0A,
		0x0A, 0x09, 0x09, 0x09, 0x09, 0x09, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x06, 0x06,
		0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04,
		0x04, 0x04, 0x04, 0x04, 0x04, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x02,
		0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x01,
		0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
		0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00
	};
	static const uint16_t hearing_threshold[3][50] = {
		{
			0x04D0, 0x04D0, 0x0440, 0x0400, 0x03E0, 0x03C0, 0x03B0, 0x03B0, 0x03A0, 0x03A0,
			0x03A0, 0x03A0, 0x03A0, 0x0390, 0x0390, 0x0390, 0x0380, 0x0380, 0x0370, 0x0370,
			0x0360, 0x0360, 0x0350, 0x0350, 0x0340, 0x0340, 0x0330, 0x0320, 0x0310, 0x0300,
			0x02F0, 0x02F0, 0x02F0, 0x02F0, 0x0300, 0x0310, 0x0340, 0x0390, 0x03E0, 0x0420,
			0x0460, 0x0490, 0x04A0, 0x0460, 0x0440, 0x0440, 0x0520, 0x0800, 0x0840, 0x0840
		},
		{
			0x04F0, 0x04F0, 0x0460, 0x0410, 0x03E0, 0x03D0, 0x03C0, 0x03B0, 0x03B0, 0x03A0,
			0x03A0, 0x03A0, 0x03A0, 0x03A0, 0x0390, 0x0390, 0x0390, 0x0380, 0x0380, 0x0380,
			0x0370, 0x0370, 0x0360, 0x0360, 0x0350, 0x0350, 0x0340, 0x0340, 0x0320, 0x0310,
			0x0300, 0x02F0, 0x02F0, 0x02F0, 0x02F0, 0x0300, 0x0320, 0x0350, 0x0390, 0x03E0,
			0x0420, 0x0450, 0x04A0, 0x0490, 0x0460, 0x0440, 0x0480, 0x0630, 0x0840, 0x0840
		},
		{
			0x0580, 0x0580, 0x04B0, 0x0450, 0x0420, 0x03F0, 0x03E0, 0x03D0, 0x03C0, 0x03B0,
			0x03B0, 0x03B0, 0x03A0, 0x03A0, 0x03A0, 0x03A0, 0x03A0, 0x03A0, 0x03A0, 0x03A0,
			0x0390, 0x0390, 0x0390, 0x0390, 0x0380, 0x0380, 0x0380, 0x0370, 0x0360, 0x0350,
			0x0340, 0x0330, 0x0320, 0x0310, 0x0300, 0x02F0, 0x02F0, 0x02F0, 0x0300, 0x0310,
			0x0330, 0x0350, 0x03C0, 0x0410, 0x0470, 0x04A0, 0x0460, 0x0440, 0x0450, 0x04E0
		}
	};
	static const uint8_t bap_tab[64] = {
		0, 1, 1, 1, 1, 1, 2, 2, 3, 3, 3, 4, 4, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9, 9, 10,
		10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15, 15, 15
	};
	static const uint16_t fast_decay[4] = { 0x3F, 0x53, 0x67, 0x7B };
	static const uint16_t slow_decay[4] = { 0x0F, 0x11, 0x13, 0x15 };
	static const uint16_t fast_gain[8]  = { 0x080, 0x100, 0x180, 0x200, 0x280, 0x300, 0x380, 0x400 };
	static const uint16_t slow_gain[4]  = { 0x540, 0x4D8, 0x478, 0x410 };
	static const uint16_t db_per_bit[4] = { 0x000, 0x700, 0x900, 0xB00 };
	static const int16_t  floor_tab[8]  = { 0x2F0, 0x2B0, 0x270, 0x230, 0x1F0, 0x170, 0x0F0, -0x800 };
	static const uint8_t  rematrix[5]   = { 13, 25, 37, 61, 253 };

	for (uint32_t band = 0; band < 51; band++)
	{
		put_be32(rom, ROM_AC3_BNDTAB + band * 4, (band < 50) ? band_start[band] : 256);
		put_be32(rom, ROM_AC3_BNDSZ + band * 4, (band < 50) ? (band_start[band + 1] - band_start[band]) : 1);
	}
	for (uint32_t i = 0; i < 211; i++)
		put_be32(rom, ROM_AC3_LATAB + i * 4, log_add[i]);
	for (uint32_t f = 0; f < 3; f++)
		for (uint32_t band = 0; band < 50; band++)
			put_be32(rom, ROM_AC3_HTH + (f * 50 + band) * 4, hearing_threshold[f][band]);
	for (uint32_t i = 0; i < 64; i++)
		put_be32(rom, ROM_AC3_BAPTAB + i * 4, bap_tab[i]);
	for (uint32_t i = 0; i < 4; i++)
	{
		put_be32(rom, ROM_AC3_FASTDEC + i * 4, fast_decay[i]);
		put_be32(rom, ROM_AC3_SLOWDEC + i * 4, slow_decay[i]);
		put_be32(rom, ROM_AC3_SLOWGAIN + i * 4, slow_gain[i]);
		put_be32(rom, ROM_AC3_DBPB + i * 4, db_per_bit[i]);
	}
	for (uint32_t i = 0; i < 8; i++)
	{
		put_be32(rom, ROM_AC3_FASTGAIN + i * 4, fast_gain[i]);
		put_be32(rom, ROM_AC3_FLOOR + i * 4, (uint32_t)(int32_t)floor_tab[i]);
		put_be32(rom, ROM_AC3_DELTA + i * 4, (uint32_t)(((int32_t)i - ((i >= 4) ? 3 : 4)) * 128));
	}
	for (uint32_t i = 0; i < 5; i++)
		put_be32(rom, ROM_AC3_REMATRIX + i * 4, rematrix[i]);
	for (uint32_t i = 0; i < 16; i++)
	{
		uint32_t band = 0;
		while (band_start[band + 1] <= 37 + 12 * i)
			band++;
		put_be32(rom, ROM_AC3_CPL_BAND + i * 4, band);
	}
}

static void build_frame_sizes(uint8_t *rom)
{
	static const uint16_t bit_rates[19] = {
		32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640
	};
	for (uint32_t fscod = 0; fscod < 3; fscod++)
	{
		for (uint32_t code = 0; code < 38; code++)
		{
			const uint32_t rate = bit_rates[code >> 1];
			uint32_t words;
			if (fscod == 0) words = rate * 2;
			else if (fscod == 2) words = rate * 3;
			else words = (rate * 320) / 147 + (code & 1);
			put_be32(rom, ROM_AC3_FRAME_SIZE + (fscod * 38 + code) * 4, words);
		}
	}
}

static void build_crc_table(uint8_t *rom)
{
	for (uint32_t i = 0; i < 256; i++)
	{
		uint32_t crc = i << 8;
		for (uint32_t b = 0; b < 8; b++)
			crc = (crc & 0x8000) ? ((crc << 1) ^ 0x8005) : (crc << 1);
		put_be32(rom, ROM_AC3_CRC + i * 4, crc & 0xFFFF);
	}
}

static void build_channel_modes(uint8_t *rom)
{
	static const uint32_t modes[8] = {
		0xA0000202, 0x40000101, 0xA0000202, 0xE0000303,
		0xB0000213, 0xF0000314, 0xB8000224, 0xF8000325
	};
	for (uint32_t i = 0; i < 8; i++)
		put_be32(rom, ROM_AC3_ACMOD + i * 4, modes[i]);

	static const int8_t slots[8][6] = {
		{ 0, 2, 5, -1, -1, -1 },
		{ 1, 5, -1, -1, -1, -1 },
		{ 0, 2, 5, -1, -1, -1 },
		{ 0, 1, 2, 5, -1, -1 },
		{ 0, 2, 3, 5, -1, -1 },
		{ 0, 1, 2, 3, 5, -1 },
		{ 0, 2, 3, 4, 5, -1 },
		{ 0, 1, 2, 3, 4, 5 }
	};
	for (uint32_t i = 0; i < 8; i++)
		for (uint32_t c = 0; c < 6; c++)
			put_be32(rom, ROM_AC3_CHANNEL_SLOT + (i * 6 + c) * 4, (uint32_t)(int32_t)slots[i][c]);
}

static void build_mix_levels(uint8_t *rom)
{
	const double m3dB = std::sqrt(0.5), m45dB = std::pow(2.0, -0.75);
	const double clev[4] = { m3dB, m45dB, 0.5, m45dB };
	const double slev[4] = { m3dB, 0.5, 0.0, 0.5 };
	for (uint32_t i = 0; i < 4; i++)
	{
		put_be32(rom, ROM_AC3_CLEV + i * 4, (uint32_t)(clev[i] * 2147483647.0));
		put_be32(rom, ROM_AC3_SLEV + i * 4, (uint32_t)(slev[i] * 2147483647.0));
	}
}

static void build_exponent_groups(uint8_t *rom)
{
	static const int32_t  offsets[3] = { 1, 4, 10 };
	static const uint32_t sizes[3]   = { 3, 6, 12 };
	for (uint32_t i = 0; i < 3; i++)
	{
		put_be32(rom, ROM_AC3_GROUP_OFFSET + i * 4, (uint32_t)offsets[i]);
		put_be32(rom, ROM_AC3_GROUP_RECIP + i * 4, (uint32_t)((0x80000000ULL + sizes[i] - 1) / sizes[i]));
	}
}

static void build_sixths(uint8_t *rom)
{
	put_be32(rom, ROM_AC3_SIXTHS, 0x80000001U);
	for (uint32_t k = 1; k < 6; k++)
	{
		const float x = (float)std::pow(2.0, -(double)k / 6.0);
		put_be32(rom, ROM_AC3_SIXTHS + k * 4, (uint32_t)((int32_t)-std::nearbyint((double)x * 8388608.0) * 256));
	}
}

static inline uint32_t mpa_pointer(uint32_t offset)
{
	return 0x20000000U + offset - ROM_MPA;
}

static void build_mpa_quantizers(uint8_t *rom)
{
	for (uint32_t c = 0; c < 18; c++)
	{
		static const uint32_t small[4] = { 3, 5, 7, 9 };
		const uint32_t levels = (c < 4) ? small[c] : ((c < 17) ? (1U << c) - 1 : 3);
		const bool grouped = (c == 0 || c == 1 || c == 3);
		uint32_t b = 0, b3 = 0;
		while ((1U << b) < levels) b++;
		while ((1ULL << b3) < (uint64_t)levels * levels * levels) b3++;
		put_be32(rom, ROM_MPA_QUANT_BITS + c * 4, grouped ? (uint32_t)-(int32_t)b3 : b);
		put_be32(rom, ROM_MPA_QUANT_D + c * 4,
			(c < 4 || c == 17) ? ((c == 2) ? 0x20000000U : 0x40000000U) : (0x40000000U >> (c - 2)));
		const uint64_t m = ((100000000000ULL << (b + 1)) + levels) / (2ULL * levels);
		put_be32(rom, ROM_MPA_QUANT_C + c * 4, (uint32_t)((m << 19) / 48828125ULL));
		if (c < 4)
		{
			put_be32(rom, ROM_MPA_GROUP_RECIP + c * 4, grouped ? (uint32_t)(0x100000000ULL / levels) : 0);
			put_be32(rom, ROM_MPA_GROUP_LEVELS + c * 4, grouped ? ((b << 4) | levels) : 0);
		}
	}
}

static void build_mpa_allocation(uint8_t *rom)
{
	static const uint8_t rows[9][16] = {
		{ 4, 0, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 },
		{ 4, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 16 },
		{ 3, 0, 1, 2, 3, 4, 5, 16 },
		{ 2, 0, 1, 16 },
		{ 4, 0, 1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
		{ 3, 0, 1, 3, 4, 5, 6, 7 },
		{ 4, 17, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
		{ 4, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 },
		{ 2, 0, 1, 3 }
	};
	static const uint8_t runs[6][4][2] = {
		{ { 3, 0 }, { 8, 1 }, { 12, 2 }, { 4, 3 } },
		{ { 3, 0 }, { 8, 1 }, { 12, 2 }, { 7, 3 } },
		{ { 2, 4 }, { 6, 5 } },
		{ { 2, 4 }, { 10, 5 } },
		{ { 32, 6 } },
		{ { 4, 7 }, { 7, 5 }, { 19, 8 } }
	};
	uint32_t offset = ROM_MPA_ALLOC, row_offset[9], table_offset[6];
	for (uint32_t r = 0; r < 9; r++)
	{
		row_offset[r] = offset;
		const uint32_t codes = (r == 6) ? 14 : (1U << rows[r][0]) - 1;
		put_be32(rom, offset, rows[r][0]);
		for (uint32_t i = 0; i < codes; i++)
			put_be32(rom, offset + 4 + i * 4, rows[r][1 + i] + 1U);
		offset += 4 + codes * 4;
	}
	for (uint32_t t = 0; t < 6; t++)
	{
		table_offset[t] = offset;
		uint32_t sblimit = 0;
		for (uint32_t i = 0; i < 4 && runs[t][i][0]; i++)
		{
			put_be32(rom, offset, runs[t][i][0]);
			put_be32(rom, offset + 4, mpa_pointer(row_offset[runs[t][i][1]]));
			sblimit += runs[t][i][0];
			offset += 8;
		}
		put_be32(rom, offset, 0);
		put_be32(rom, offset + 4, sblimit);
		offset += 8;
	}
	for (uint32_t t = 0; t < 6; t++)
		put_be32(rom, offset + t * 4, mpa_pointer(table_offset[t]));
}

static void build_mpa_table_select(uint8_t *rom)
{
	static const uint32_t kbps[15] = { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 };
	for (uint32_t stereo = 0; stereo < 2; stereo++)
	{
		for (uint32_t i = 0; i < 16; i++)
		{
			const bool allowed = stereo ? (i == 0 || i == 4 || (i >= 6 && i <= 14)) : (i <= 9 || i == 11);
			uint32_t entry = 0xFFFF;
			if (allowed)
			{
				const uint32_t per_channel = (i == 0) ? 1000 : (kbps[i] >> stereo);
				const uint32_t low44 = (per_channel <= 48) ? 2 : ((per_channel <= 80) ? 0 : 1);
				const uint32_t low48 = (per_channel <= 48) ? 2 : 0;
				const uint32_t low32 = (per_channel <= 48) ? 3 : low44;
				entry = 0xF000 | (low32 << 8) | (low48 << 4) | low44;
			}
			const uint32_t at = ROM_MPA_TABLE_SELECT + (((stereo * 16 + i) ^ 1) * 2);
			rom[at + 0] = (uint8_t)(entry >> 8);
			rom[at + 1] = (uint8_t)entry;
		}
	}
}

static void build_mpa_frame_bits(uint8_t *rom)
{
	static const uint16_t kbps[4][14] = {
		{ 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
		{ 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 },
		{ 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 },
		{ 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 }
	};
	static const uint32_t hz[2][3] = { { 44100, 48000, 32000 }, { 22050, 24000, 16000 } };
	uint32_t offset = ROM_MPA_FRAME_BITS;
	for (uint32_t t = 0; t < 4; t++)
	{
		for (uint32_t f = 0; f < 3; f++)
		{
			const uint32_t fs = hz[t >> 1][f];
			for (uint32_t i = 0; i < 14; i++)
			{
				const uint32_t bps = kbps[t][i] * 1000U;
				const uint32_t bits = (t == 0 || t == 2) ? (12 * bps / fs) * 32 :
				                      ((t == 1) ? (144 * bps / fs) * 8 : 1152 * bps / fs);
				put_be32(rom, offset + 4 + i * 4, bits);
			}
			offset += 64;
		}
	}
}

static const int32_t k_mpa_window[257] = {
	0, -1, -1, -1, -1, -1, -1, -2, -2, -2, -2, -3,
	-3, -4, -4, -5, -5, -6, -7, -7, -8, -9, -10, -11,
	-13, -14, -16, -17, -19, -21, -24, -26, -29, -31, -35, -38,
	-41, -45, -49, -53, -58, -63, -68, -73, -79, -85, -91, -97,
	-104, -111, -117, -125, -132, -139, -147, -154, -161, -169, -176, -183,
	-190, -196, -202, -208, 213, 218, 222, 225, 227, 228, 228, 227,
	224, 221, 215, 208, 200, 189, 177, 163, 146, 127, 106, 83,
	57, 29, -2, -36, -72, -111, -153, -197, -244, -294, -347, -401,
	-459, -519, -581, -645, -711, -779, -848, -919, -991, -1064, -1137, -1210,
	-1283, -1356, -1428, -1498, -1567, -1634, -1698, -1759, -1817, -1870, -1919, -1962,
	-2001, -2032, -2057, -2075, -2085, -2087, -2080, -2063, 2037, 2000, 1952, 1893,
	1822, 1739, 1644, 1535, 1414, 1280, 1131, 970, 794, 605, 402, 185,
	-45, -288, -545, -814, -1095, -1388, -1692, -2006, -2330, -2663, -3004, -3351,
	-3705, -4063, -4425, -4788, -5153, -5517, -5879, -6237, -6589, -6935, -7271, -7597,
	-7910, -8209, -8491, -8755, -8998, -9219, -9416, -9585, -9727, -9838, -9916, -9959,
	-9966, -9935, -9863, -9750, -9592, -9389, -9139, -8840, -8492, -8092, -7640, -7134,
	6574, 5959, 5288, 4561, 3776, 2935, 2037, 1082, 70, -998, -2122, -3300,
	-4533, -5818, -7154, -8540, -9975, -11455, -12980, -14548, -16155, -17799, -19478, -21189,
	-22929, -24694, -26482, -28289, -30112, -31947, -33791, -35640, -37489, -39336, -41176, -43006,
	-44821, -46617, -48390, -50137, -51853, -53534, -55178, -56778, -58333, -59838, -61289, -62684,
	-64019, -65290, -66494, -67629, -68692, -69679, -70590, -71420, -72169, -72835, -73415, -73908,
	-74313, -74630, -74856, -74992, 75038
};

static void build_mpa_synthesis(uint8_t *rom)
{
	for (uint32_t k = 0; k < 64; k++)
	{
		const double printed = std::floor(std::pow(2.0, 1.0 - k / 3.0) * 1e14 + 0.5);
		put_be32(rom, ROM_MPA_SCALEFACTOR + k * 4, (uint32_t)std::trunc(printed * 2097152.0 / 1e14) << 8);
	}
	put_be32(rom, ROM_MPA_SCALEFACTOR + 64 * 4, 0xDEADBEEFU);
	for (uint32_t k = 0; k < 128; k++)
		put_be32(rom, ROM_MPA_COS + k * 4, (uint32_t)((int32_t)std::trunc(std::cos(PI * k / 64.0) * 8388607.0) * 256));
	for (uint32_t r = 0; r <= 32; r++)
	{
		for (uint32_t k = 0; k < 8; k++)
		{
			const uint32_t i = r + 32 * k;
			int64_t d = (i <= 256) ? k_mpa_window[i] : 0;
			if (r == 32 && (k & 1)) d = -d;
			const int64_t printed = ((d < 0 ? -d : d) * 1953125 + 63) / 128;
			int64_t v = printed * 4194304 / 1000000000;
			if (d < 0) v = -v;
			put_be32(rom, ROM_MPA_WINDOW + (r * 8 + k) * 4, (uint32_t)((int32_t)v * 256));
		}
	}
}

} // namespace

void nuon_build_mpe0_dtrom(uint8_t rom[16384])
{
	memset(rom, 0, 0x4000);
	build_generic_tables(rom);
	build_sixths(rom);
	build_frame_sizes(rom);
	build_crc_table(rom);
	build_channel_modes(rom);
	build_mix_levels(rom);
	build_exponent_groups(rom);
	build_bit_allocation(rom);
	build_mantissas(rom);
	build_fft_twiddles(rom);
	build_imdct_twiddles(rom, ROM_AC3_TWIDDLE_256, 256);
	build_imdct_twiddles(rom, ROM_AC3_TWIDDLE_512, 512);
	build_kbd_window(rom);
	build_mpa_quantizers(rom);
	build_mpa_allocation(rom);
	build_mpa_table_select(rom);
	build_mpa_frame_bits(rom);
	build_mpa_synthesis(rom);
}
