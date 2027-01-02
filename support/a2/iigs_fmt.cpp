// Apple IIgs disk-format conversions (pure, dependency-free codec).
// See iigs_fmt.h and IIGS_DISK_SUPPORT.md.

#include "iigs_fmt.h"
#include <string.h>

// ---------------------------------------------------------------------------
// little/big-endian helpers
// ---------------------------------------------------------------------------
static inline uint16_t rd_le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd_le32(const uint8_t *p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint32_t rd_be32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static inline void wr_le16(uint8_t *p, uint16_t v) { p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; }
static inline void wr_le32(uint8_t *p, uint32_t v) {
	p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; p[2] = (v >> 16) & 0xff; p[3] = (v >> 24) & 0xff;
}
static inline void wr_be32(uint8_t *p, uint32_t v) {
	p[0] = (v >> 24) & 0xff; p[1] = (v >> 16) & 0xff; p[2] = (v >> 8) & 0xff; p[3] = v & 0xff;
}

// ---------------------------------------------------------------------------
// CRC32 (zlib/WOZ compatible)
// ---------------------------------------------------------------------------
uint32_t woz_crc32(const uint8_t *data, size_t len)
{
	uint32_t crc = 0xFFFFFFFFu;
	for (size_t i = 0; i < len; i++) {
		crc ^= data[i];
		for (int b = 0; b < 8; b++)
			crc = (crc >> 1) ^ (0xEDB88320u & (~(crc & 1) + 1));
	}
	return crc ^ 0xFFFFFFFFu;
}

// ===========================================================================
// 2MG / 2IMG
// ===========================================================================
int twomg_parse(const uint8_t *buf, size_t size, TwoMG *out)
{
	if (size < 64 || memcmp(buf, "2IMG", 4) != 0) return 0;

	uint16_t hdr_len   = rd_le16(buf + 8);
	uint32_t format    = rd_le32(buf + 12);
	uint32_t flags     = rd_le32(buf + 16);
	uint32_t blocks    = rd_le32(buf + 20);
	uint32_t data_off  = rd_le32(buf + 24);
	uint32_t data_len  = rd_le32(buf + 28);

	// data_len can be 0 for ProDOS images -- derive from block count.
	if (data_len == 0) data_len = blocks * A2_BLOCK_SIZE;

	// Validate before trusting (matches sim_blkdevice.cpp).
	if (hdr_len != 64 || data_off < 64 ||
	    (uint64_t)data_off + data_len > size)
		return 0;

	if (out) {
		out->format          = format;
		out->flags           = flags;
		out->blocks          = blocks;
		out->data_offset     = data_off;
		out->data_len        = data_len;
		out->write_protected = (flags & 0x80000000u) ? 1 : 0;
	}
	return 1;
}

size_t twomg_build(uint8_t *out, size_t out_cap,
                   const uint8_t *payload, uint32_t payload_len, uint32_t format)
{
	size_t total = 64 + (size_t)payload_len;
	if (out_cap < total) return 0;

	memset(out, 0, 64);
	memcpy(out, "2IMG", 4);
	memcpy(out + 4, "MSTR", 4);                 // creator
	wr_le16(out + 8, 64);                        // header length
	wr_le16(out + 10, 1);                        // version
	wr_le32(out + 12, format);                   // image format
	wr_le32(out + 16, 0x00000100u);              // flags (volume-number-valid bit)
	wr_le32(out + 20, payload_len / A2_BLOCK_SIZE);  // block count
	wr_le32(out + 24, 64);                       // data offset
	wr_le32(out + 28, payload_len);              // data length

	memcpy(out + 64, payload, payload_len);
	return total;
}

// ===========================================================================
// DiskCopy 4.2
// ===========================================================================
uint32_t dc42_checksum(const uint8_t *data, size_t len)
{
	uint32_t chk = 0;
	// Iterate big-endian 16-bit words: add, then rotate right by 1.
	for (size_t i = 0; i + 1 < len; i += 2) {
		uint16_t w = (uint16_t)((data[i] << 8) | data[i + 1]);
		chk += w;
		chk = (chk >> 1) | (chk << 31);
	}
	return chk;
}

int dc42_probe(const uint8_t *buf, size_t size)
{
	if (size < 84) return 0;
	uint8_t  namelen  = buf[0];
	uint32_t dataSize = rd_be32(buf + 0x40);
	uint32_t tagSize  = rd_be32(buf + 0x44);
	if (namelen > 63) return 0;
	if (buf[0x52] != 0x01 || buf[0x53] != 0x00) return 0;   // magic 0x0100
	if (dataSize == 0 || (dataSize & 511)) return 0;         // multiple of 512
	if (tagSize % 12) return 0;                              // tags are 12 B/block
	if ((uint64_t)84 + dataSize + tagSize != size) return 0; // exact size equation
	return 1;
}

int dc42_parse(const uint8_t *buf, size_t size, DC42 *out)
{
	if (!dc42_probe(buf, size)) return 0;
	if (out) {
		out->data_size     = rd_be32(buf + 0x40);
		out->tag_size      = rd_be32(buf + 0x44);
		out->data_checksum = rd_be32(buf + 0x48);
		out->tag_checksum  = rd_be32(buf + 0x4C);
		out->disk_format   = buf[0x50];
		out->format_byte   = buf[0x51];
	}
	return 1;
}

size_t dc42_build(uint8_t *out, size_t out_cap, const uint8_t *payload,
                  uint32_t payload_len, uint8_t format_byte, const char *name)
{
	size_t total = 84 + (size_t)payload_len;
	if (out_cap < total) return 0;

	memset(out, 0, 84);
	size_t nl = name ? strlen(name) : 0;
	if (nl > 63) nl = 63;
	out[0] = (uint8_t)nl;
	if (nl) memcpy(out + 1, name, nl);

	wr_be32(out + 0x40, payload_len);            // dataSize
	wr_be32(out + 0x44, 0);                       // tagSize (no tags)
	wr_be32(out + 0x48, dc42_checksum(payload, payload_len)); // dataChecksum
	wr_be32(out + 0x4C, 0);                       // tagChecksum
	out[0x50] = (payload_len == A2_35_IMAGE_SIZE) ? 1 : 0;   // diskFormat
	out[0x51] = format_byte;                       // formatByte (0x24 = ProDOS)
	out[0x52] = 0x01; out[0x53] = 0x00;            // magic

	memcpy(out + 84, payload, payload_len);
	return total;
}

// ===========================================================================
// WOZ disk type
// ===========================================================================
int woz_disk_type(const uint8_t *buf, size_t size)
{
	if (size < 12) return -1;
	if (memcmp(buf, "WOZ1", 4) != 0 && memcmp(buf, "WOZ2", 4) != 0) return -1;

	// Walk chunks looking for INFO; disk type is INFO data byte +1.
	size_t pos = 12;
	while (pos + 8 <= size) {
		uint32_t csize = rd_le32(buf + pos + 4);
		if (memcmp(buf + pos, "INFO", 4) == 0) {
			if (pos + 8 + 2 <= size) return buf[pos + 8 + 1];
			return -1;
		}
		pos += 8 + csize;
	}
	return -1;
}

// ===========================================================================
// 140K sector order (DOS 3.3 <-> ProDOS), with automated detection
// ( these files are infamously inconsistent,
//    .do/.po have no headers, and .dsk are sometimes renamed .do/.po files..! )
// ===========================================================================
// File sector index -> physical sector ID.
static const uint8_t DOS_PHYSICAL[16] =
    { 0x00, 0x07, 0x0E, 0x06, 0x0D, 0x05, 0x0C, 0x04,
      0x0B, 0x03, 0x0A, 0x02, 0x09, 0x01, 0x08, 0x0F };
static const uint8_t PRODOS_PHYSICAL[16] =
    { 0x00, 0x08, 0x01, 0x09, 0x02, 0x0A, 0x03, 0x0B,
      0x04, 0x0C, 0x05, 0x0D, 0x06, 0x0E, 0x07, 0x0F };

static int sector_for_physical(const uint8_t map[16], int physical)
{
	for (int i = 0; i < A2_SECTORS_PER_TRACK; i++)
		if (map[i] == physical) return i;
	return -1;
}

static void reorder_track(uint8_t *dst, const uint8_t *src,
                          const uint8_t src_map[16], const uint8_t dst_map[16])
{
	for (int d = 0; d < A2_SECTORS_PER_TRACK; d++) {
		int s = sector_for_physical(src_map, dst_map[d]);
		memcpy(dst + d * A2_SECTOR_SIZE, src + s * A2_SECTOR_SIZE, A2_SECTOR_SIZE);
	}
}

static void reorder_140k(uint8_t *dst, const uint8_t *src,
                         const uint8_t src_map[16], const uint8_t dst_map[16])
{
	for (int t = 0; t < A2_TRACKS_525; t++) {
		const uint8_t *st = src + (size_t)t * A2_TRACK_SIZE;
		uint8_t *dt = dst + (size_t)t * A2_TRACK_SIZE;
		reorder_track(dt, st, src_map, dst_map);
	}
}

void a2_dos_to_prodos(uint8_t *dst, const uint8_t *src)
{
	reorder_140k(dst, src, DOS_PHYSICAL, PRODOS_PHYSICAL);
}

void a2_prodos_to_dos(uint8_t *dst, const uint8_t *src)
{
	reorder_140k(dst, src, PRODOS_PHYSICAL, DOS_PHYSICAL);
}

void a2_dos_track_to_prodos(uint8_t *dst, const uint8_t *src)
{
	reorder_track(dst, src, DOS_PHYSICAL, PRODOS_PHYSICAL);
}

int a2_dos_sector_to_prodos(int dos_file_sector)
{
	if (dos_file_sector < 0 || dos_file_sector >= A2_SECTORS_PER_TRACK) return -1;
	return sector_for_physical(PRODOS_PHYSICAL, DOS_PHYSICAL[dos_file_sector]);
}

static void read_ordered_sector(uint8_t *dst, const uint8_t *image, int track,
                                int target_sector, const uint8_t source_map[16],
                                const uint8_t target_map[16])
{
	int source_sector = sector_for_physical(source_map, target_map[target_sector]);
	const uint8_t *src = image + (size_t)track * A2_TRACK_SIZE +
	                     (size_t)source_sector * A2_SECTOR_SIZE;
	memcpy(dst, src, A2_SECTOR_SIZE);
}

static int prodos_volume_probe(const uint8_t *image, const uint8_t source_map[16])
{
	uint8_t block[512];
	read_ordered_sector(block, image, 0, 4, source_map, PRODOS_PHYSICAL);
	read_ordered_sector(block + 256, image, 0, 5, source_map, PRODOS_PHYSICAL);

	const uint8_t *entry = block + 4;
	int name_len = entry[0] & 0x0F;
	if ((entry[0] & 0xF0) != 0xF0 || name_len < 1 || name_len > 15) return 0;
	if (entry[1] < 'A' || entry[1] > 'Z') return 0;
	for (int i = 1; i < name_len; i++) {
		uint8_t c = entry[1 + i];
		if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.')) return 0;
	}
	if (entry[0x1F] != 0x27 || entry[0x20] != 0x0D) return 0;
	uint16_t bitmap = rd_le16(entry + 0x23);
	uint16_t blocks = rd_le16(entry + 0x25);
	return bitmap >= 3 && bitmap < blocks && blocks == (A2_525_IMAGE_SIZE / A2_BLOCK_SIZE);
}

static int dos_vtoc_probe(const uint8_t *image, const uint8_t source_map[16])
{
	uint8_t vtoc[A2_SECTOR_SIZE];
	read_ordered_sector(vtoc, image, 17, 0, source_map, DOS_PHYSICAL);
	return vtoc[1] == 17 && vtoc[2] < 16 && vtoc[3] == 3 &&
	       vtoc[0x34] == A2_TRACKS_525 && vtoc[0x35] == A2_SECTORS_PER_TRACK &&
	       rd_le16(vtoc + 0x36) == A2_SECTOR_SIZE;
}

A2SectorOrder a2_detect_525_order(const uint8_t *image, size_t size)
{
	if (!image || size != A2_525_IMAGE_SIZE) return A2_ORDER_UNKNOWN;

	int po_direct = prodos_volume_probe(image, PRODOS_PHYSICAL);
	int do_direct = dos_vtoc_probe(image, DOS_PHYSICAL);
	if (po_direct) return A2_ORDER_PRODOS;
	if (do_direct) return A2_ORDER_DOS;

	if (prodos_volume_probe(image, DOS_PHYSICAL)) return A2_ORDER_DOS;
	if (dos_vtoc_probe(image, PRODOS_PHYSICAL)) return A2_ORDER_PRODOS;
	return A2_ORDER_UNKNOWN;
}

static int ext_is_ascii(const char *ext, const char *want)
{
	if (!ext || !want) return 0;
	while (*ext && *want) {
		char a = *ext++;
		char b = *want++;
		if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
		if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
		if (a != b) return 0;
	}
	return *ext == 0 && *want == 0;
}

A2SectorOrder a2_resolve_525_order(const uint8_t *image, size_t size, const char *ext)
{
	if (size != A2_525_IMAGE_SIZE ||
	    !(ext_is_ascii(ext, "po") || ext_is_ascii(ext, "do") || ext_is_ascii(ext, "dsk")))
		return A2_ORDER_UNKNOWN;

	A2SectorOrder detected = a2_detect_525_order(image, size);
	if (detected != A2_ORDER_UNKNOWN) return detected;
	return ext_is_ascii(ext, "po") ? A2_ORDER_PRODOS : A2_ORDER_DOS;
}

// ===========================================================================
// 5.25" 6-and-2 GCR (DSK <-> NIB), ported from dsk2nib_lib.cpp
// ===========================================================================
#define PRIMARY_BUF_LEN   256
#define SECONDARY_BUF_LEN 86
#define DATA_LEN          (PRIMARY_BUF_LEN + SECONDARY_BUF_LEN)
#define GAP1_LEN          48
#define GAP2_LEN          5
#define BYTES_PER_NIB_SECTOR 416
#define DEFAULT_VOLUME    254
#define GAP_BYTE          0xff

static const uint8_t addr_prolog[] = { 0xd5, 0xaa, 0x96 };
static const uint8_t addr_epilog[] = { 0xde, 0xaa, 0xeb };
static const uint8_t data_prolog[] = { 0xd5, 0xaa, 0xad };
static const uint8_t data_epilog[] = { 0xde, 0xaa, 0xeb };

static const uint8_t gcr6_table[0x40] = {
	0x96, 0x97, 0x9a, 0x9b, 0x9d, 0x9e, 0x9f, 0xa6,
	0xa7, 0xab, 0xac, 0xad, 0xae, 0xaf, 0xb2, 0xb3,
	0xb4, 0xb5, 0xb6, 0xb7, 0xb9, 0xba, 0xbb, 0xbc,
	0xbd, 0xbe, 0xbf, 0xcb, 0xcd, 0xce, 0xcf, 0xd3,
	0xd6, 0xd7, 0xd9, 0xda, 0xdb, 0xdc, 0xdd, 0xde,
	0xdf, 0xe5, 0xe6, 0xe7, 0xe9, 0xea, 0xeb, 0xec,
	0xed, 0xee, 0xef, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6,
	0xf7, 0xf9, 0xfa, 0xfb, 0xfc, 0xfd, 0xfe, 0xff
};

static inline uint8_t translate(uint8_t b) { return gcr6_table[b & 0x3f]; }

static uint8_t untranslate(uint8_t x)
{
	const uint8_t *p = (const uint8_t *)memchr(gcr6_table, x, 0x40);
	return p ? (uint8_t)(p - gcr6_table) : 0x80;
}

static void odd_even_encode(uint8_t a[2], int i)
{
	a[0] = ((i >> 1) & 0x55) | 0xaa;
	a[1] = (i & 0x55) | 0xaa;
}
static uint8_t odd_even_decode(uint8_t b1, uint8_t b2)
{
	return (uint8_t)(((b1 << 1) & 0xaa) | (b2 & 0x55));
}

// Encode one 256-byte sector's data field (342 nibbles + checksum) at dest.
static void nibbilize(const uint8_t *src, uint8_t *dest)
{
	uint8_t primary[PRIMARY_BUF_LEN];
	uint8_t secondary[SECONDARY_BUF_LEN];
	memset(secondary, 0, sizeof(secondary));

	for (int i = 0; i < PRIMARY_BUF_LEN; i++) {
		primary[i] = src[i] >> 2;
		int index = i % SECONDARY_BUF_LEN;
		int section = i / SECONDARY_BUF_LEN;
		uint8_t pair = ((src[i] & 2) >> 1) | ((src[i] & 1) << 1);
		secondary[index] |= pair << (section * 2);
	}

	int idx = 0;
	dest[idx++] = translate(secondary[0]);
	for (int i = 1; i < SECONDARY_BUF_LEN; i++)
		dest[idx++] = translate(secondary[i] ^ secondary[i - 1]);
	dest[idx++] = translate(primary[0] ^ secondary[SECONDARY_BUF_LEN - 1]);
	for (int i = 1; i < PRIMARY_BUF_LEN; i++)
		dest[idx++] = translate(primary[i] ^ primary[i - 1]);
	dest[idx++] = translate(primary[PRIMARY_BUF_LEN - 1]);   // data checksum
}

// Build one full 6656-byte NIB track from a 4096-byte DOS-order track.
static void nib_track_from_dsk(uint8_t *nibtrack, const uint8_t *dsktrack, int track)
{
	for (int position = 0; position < A2_SECTORS_PER_TRACK; position++) {
		int sector = DOS_PHYSICAL[position];
		int file_sector = DOS_PHYSICAL[sector];
		const uint8_t *sec = dsktrack + file_sector * A2_SECTOR_SIZE;

		uint8_t *o = nibtrack + position * BYTES_PER_NIB_SECTOR;
		memset(o, GAP_BYTE, GAP1_LEN);
		o += GAP1_LEN;

		// address field
		memcpy(o, addr_prolog, 3); o += 3;
		odd_even_encode(o, DEFAULT_VOLUME); o += 2;
		odd_even_encode(o, track);          o += 2;
		odd_even_encode(o, sector);         o += 2;
		odd_even_encode(o, DEFAULT_VOLUME ^ track ^ sector); o += 2;
		memcpy(o, addr_epilog, 3); o += 3;

		memset(o, GAP_BYTE, GAP2_LEN); o += GAP2_LEN;

		// data field
		memcpy(o, data_prolog, 3); o += 3;
		nibbilize(sec, o); o += DATA_LEN + 1;
		memcpy(o, data_epilog, 3); o += 3;
	}
}

void a2_dsk_to_nib(uint8_t *nib, const uint8_t *dsk)
{
	for (int t = 0; t < A2_TRACKS_525; t++)
		nib_track_from_dsk(nib + (size_t)t * A2_NIB_TRACK_SIZE,
		                   dsk + (size_t)t * A2_TRACK_SIZE, t);
}

// Parse one NIB sector out of a byte stream. Returns 1 and fills sector/track
// and the number of bytes scanned/decoded on success.
static int parse_nib_sector(const uint8_t *d, int len, uint8_t *out256,
                            int *track, int *sector, int *consumed)
{
	int pos = 0, state = 0;
	uint8_t vol = 0;
	uint8_t primary[PRIMARY_BUF_LEN], secondary[SECONDARY_BUF_LEN], checksum;
	*consumed = 0;

	while (pos < len) {
		uint8_t b = d[pos++];
		switch (state) {
		case 0: if (b == 0xd5) state = 1; break;
		case 1: state = (b == 0xaa) ? 2 : (b == 0xd5 ? 1 : 0); break;
		case 2: state = (b == 0x96) ? 3 : (b == 0xd5 ? 1 : 0); break;
		case 3: if (pos >= len) return 0; vol     = odd_even_decode(b, d[pos++]); state = 4; break;
		case 4: if (pos >= len) return 0; *track  = odd_even_decode(b, d[pos++]); state = 5; break;
		case 5: if (pos >= len) return 0; *sector = odd_even_decode(b, d[pos++]); state = 6; break;
		case 6: {
			if (pos >= len) return 0;
			uint8_t addr_chk = odd_even_decode(b, d[pos++]);
			state = ((vol ^ *track ^ *sector) == addr_chk) ? 7 : 0;
			break;
		}
		case 7: if (b == 0xde) state = 8; break;
		case 8: state = (b == 0xaa) ? 9 : 7; break;
		case 9: if (b == 0xd5) state = 10; break;
		case 10: state = (b == 0xaa) ? 11 : (b == 0xd5 ? 10 : 9); break;
		case 11: state = (b == 0xad) ? 12 : (b == 0x96 ? 3 : (b == 0xd5 ? 10 : 9)); break;
		case 12: {
			bool bad_gcr = false;
			uint8_t v = untranslate(b);
			if (v & 0x80) bad_gcr = true;
			checksum = v & 0x3f;
			secondary[0] = checksum;
			for (int i = 1; i < SECONDARY_BUF_LEN; i++) {
				if (pos >= len) return 0;
				v = untranslate(d[pos++]);
				if (v & 0x80) bad_gcr = true;
				checksum ^= (v & 0x3f);
				secondary[i] = checksum;
			}
			for (int i = 0; i < PRIMARY_BUF_LEN; i++) {
				if (pos >= len) return 0;
				v = untranslate(d[pos++]);
				if (v & 0x80) bad_gcr = true;
				checksum ^= (v & 0x3f);
				primary[i] = checksum;
			}
			if (pos >= len) return 0;
			v = untranslate(d[pos++]);
			if (v & 0x80) bad_gcr = true;
			checksum ^= (v & 0x3f);
			if (bad_gcr || checksum != 0) {
				state = 0;
				break;
			}

			for (int i = 0; i < PRIMARY_BUF_LEN; i++) {
				int index = i % SECONDARY_BUF_LEN;
				uint8_t bit0, bit1;
				switch (i / SECONDARY_BUF_LEN) {
				case 0: bit0 = (secondary[index] & 2) > 0; bit1 = (secondary[index] & 1) > 0; break;
				case 1: bit0 = (secondary[index] & 8) > 0; bit1 = (secondary[index] & 4) > 0; break;
				default: bit0 = (secondary[index] & 0x20) > 0; bit1 = (secondary[index] & 0x10) > 0; break;
				}
				out256[i] = (primary[i] << 2) | (bit1 << 1) | bit0;
			}
			*consumed = pos;
			return 1;
		}
		default: state = 0; break;
		}
	}
	return 0;
}

// Parse a framed 5.25" byte stream (already wrapped across track seam) into a
// 4096-byte DOS-order track. Fills *valid_mask with bit fs = 1 for each valid
// DOS-order sector recovered.
static int decode_525_byte_stream(const uint8_t *buf, int len, int stop_pos,
                                  uint8_t *dt, uint16_t *valid_mask)
{
	int got = 0, pos = 0;
	uint16_t seen = 0;
	uint16_t vmask = 0;
	memset(dt, 0, A2_TRACK_SIZE);
	while (pos < stop_pos && got < A2_SECTORS_PER_TRACK) {
		uint8_t sec[A2_SECTOR_SIZE];
		int tr, s, consumed;
		if (parse_nib_sector(buf + pos, len - pos, sec, &tr, &s, &consumed)) {
			if (s >= 0 && s < A2_SECTORS_PER_TRACK) {
				uint16_t bit = (uint16_t)(1U << s);
				if (!(seen & bit)) {
					int file_sector = DOS_PHYSICAL[s];
					memcpy(dt + file_sector * A2_SECTOR_SIZE, sec, A2_SECTOR_SIZE);
					seen  |= bit;
					vmask |= (uint16_t)(1U << file_sector);
					got++;
				}
			}
			pos += (consumed > 0) ? consumed : 1;
		} else {
			pos++;
		}
	}
	if (valid_mask) *valid_mask = vmask;
	return got;
}

// Parse one 6656-byte NIB track into a 4096-byte DOS-order track (with ring wrap).
static int nib_track_to_dsk_track(const uint8_t *nt, uint8_t *dt)
{
	uint8_t ring[A2_NIB_TRACK_SIZE + BYTES_PER_NIB_SECTOR + 64];
	int data_len = A2_NIB_TRACK_SIZE;
	while (data_len > 0 && nt[data_len - 1] == 0x00) data_len--;
	if (data_len < BYTES_PER_NIB_SECTOR) data_len = A2_NIB_TRACK_SIZE;
	int tail = BYTES_PER_NIB_SECTOR + 64;
	if (tail > data_len) tail = data_len;
	memcpy(ring, nt, (size_t)data_len);
	memcpy(ring + data_len, nt, (size_t)tail);
	return decode_525_byte_stream(ring, data_len + tail, data_len, dt, NULL);
}

int a2_nib_to_dsk(uint8_t *dsk, const uint8_t *nib)
{
	int ok = 1;
	for (int t = 0; t < A2_TRACKS_525; t++) {
		int got = nib_track_to_dsk_track(nib + (size_t)t * A2_NIB_TRACK_SIZE,
		                                 dsk + (size_t)t * A2_TRACK_SIZE);
		if (got < A2_SECTORS_PER_TRACK) ok = 0;
	}
	return ok;
}

// Per-track versions of the above, for NIB write-back
void a2_dsk_track_to_nib(uint8_t *nibtrack, const uint8_t *dsktrack, int track)
{
	if (track < 0 || track >= A2_TRACKS_525) return;
	nib_track_from_dsk(nibtrack, dsktrack, track);
}

int a2_nib_track_to_dsk(const uint8_t *nibtrack, uint8_t *dsktrack)
{
	return nib_track_to_dsk_track(nibtrack, dsktrack);
}

// ===========================================================================
// 5.25" "easy WOZ" (DOS-order DSK <-> WOZ2)
// ===========================================================================
// Layout (matches make_blank_woz.py): header(12) + INFO chunk(8+60) +
// TMAP chunk(8+160) + TRKS chunk(8 + 1280 dir + BITS). First BITS block = 3.
#define WOZ_INFO_LEN   60
#define WOZ_TMAP_LEN   160
#define WOZ_TRK_DIR    (160 * 8)         // 1280
#define WOZ525_BLOCKS_PER_TRACK 13
#define WOZ525_FIRST_BLOCK 3

#define WOZ525_SIZE    (1536 + A2_TRACKS_525 * WOZ525_BLOCKS_PER_TRACK * A2_BLOCK_SIZE)

// Frame a track's WOZ BITS into disk bytes (simple self-sync framer).
// Scans up to 16,384 extra wrapped bits past bit_count (> 2.5 full 3.5" sectors)
// so any sector straddling the physical index seam (bit_count-1 -> 0) after
// formatting or rotational writes is framed intact without truncation.
static int frame_track(const uint8_t *bits, uint32_t bit_count, uint8_t *out, int out_cap)
{
	if (bit_count == 0) return 0;
	int n = 0;
	uint8_t reg = 0;
	uint32_t extra = (bit_count < 16384U) ? bit_count : 16384U;
	uint32_t limit = bit_count + extra;
	for (uint32_t i = 0; i < limit; i++) {
		uint32_t bi = (i >= bit_count) ? (i - bit_count) : i;
		int bit = (bits[bi >> 3] >> (7 - (bi & 7))) & 1;
		reg = (uint8_t)((reg << 1) | bit);
		if (reg & 0x80) {
			if (n < out_cap) out[n++] = reg;
			reg = 0;
		}
	}
	return n;
}

// Lay one NIB track out as WOZ bits. A run of 0xFF bytes that ends on a D5
// prologue is a gap: it becomes 10-bit self-sync bytes, four for every five
// bytes so the track keeps its length, and the drive's sequencer can lock on
// to the field that follows. Every other byte is written as 8 bits.
static uint32_t nib_track_to_bits(uint8_t *bits, const uint8_t *nib)
{
	uint32_t bit = 0;
	int i = 0;
	while (i < A2_NIB_TRACK_SIZE) {
		int run = 0;
		while (i + run < A2_NIB_TRACK_SIZE && nib[i + run] == 0xFF) run++;
		int gap = run && (i + run == A2_NIB_TRACK_SIZE || nib[i + run] == 0xD5);
		int count = gap ? run * 4 / 5 : (run ? run : 1);
		int width = gap ? 10 : 8;
		for (int k = 0; k < count; k++) {
			uint8_t v = run ? 0xFF : nib[i];
			for (int b = 7; b >= 0; b--, bit++)
				if (v & (1 << b)) bits[bit >> 3] |= 0x80 >> (bit & 7);
			bit += width - 8;
		}
		i += run ? run : 1;
	}
	return bit;
}

static void woz_put_chunk_hdr(uint8_t *p, const char *id, uint32_t size)
{
	memcpy(p, id, 4);
	wr_le32(p + 4, size);
}

size_t a2_nib_to_woz525(uint8_t *woz, size_t woz_cap, const uint8_t *nib)
{
	if (woz_cap < WOZ525_SIZE) return 0;
	memset(woz, 0, WOZ525_SIZE);

	uint8_t *p = woz;
	// File header (CRC filled in at the end)
	memcpy(p, "WOZ2", 4);
	p[4] = 0xFF; p[5] = 0x0A; p[6] = 0x0D; p[7] = 0x0A;
	// p[8..11] CRC later
	p += 12;

	// INFO chunk
	woz_put_chunk_hdr(p, "INFO", WOZ_INFO_LEN); p += 8;
	uint8_t *info = p;
	info[0] = 2;     // version
	info[1] = 1;     // disk type 5.25"
	info[2] = 0;     // write protected
	info[3] = 0;     // synchronized
	info[4] = 0;     // cleaned
	memset(info + 5, ' ', 32);
	memcpy(info + 5, "MiSTer IIgs easy-WOZ 5.25", 25);
	info[37] = 1;    // sides
	info[38] = 0;    // boot sector format
	info[39] = 32;   // optimal bit timing (4us)
	wr_le16(info + 44, WOZ525_BLOCKS_PER_TRACK);   // largest track
	p += WOZ_INFO_LEN;

	// TMAP chunk (quarter-track map; whole tracks at t*4 +/- 1)
	woz_put_chunk_hdr(p, "TMAP", WOZ_TMAP_LEN); p += 8;
	uint8_t *tmap = p;
	memset(tmap, 0xFF, WOZ_TMAP_LEN);
	for (int t = 0; t < A2_TRACKS_525; t++) {
		int center = t * 4;
		for (int off = -1; off <= 1; off++) {
			int idx = center + off;
			if (idx >= 0 && idx < WOZ_TMAP_LEN) tmap[idx] = (uint8_t)t;
		}
	}
	p += WOZ_TMAP_LEN;

	// TRKS chunk: 1280-byte dir + BITS data
	uint32_t trks_data_len = WOZ_TRK_DIR + A2_TRACKS_525 * WOZ525_BLOCKS_PER_TRACK * A2_BLOCK_SIZE;
	woz_put_chunk_hdr(p, "TRKS", trks_data_len); p += 8;
	uint8_t *trk_dir = p;                    // 160 * 8
	uint8_t *bits = p + WOZ_TRK_DIR;
	int block = WOZ525_FIRST_BLOCK;
	for (int t = 0; t < A2_TRACKS_525; t++) {
		uint8_t *e = trk_dir + t * 8;
		wr_le16(e + 0, (uint16_t)block);                 // starting block
		wr_le16(e + 2, WOZ525_BLOCKS_PER_TRACK);          // block count
		wr_le32(e + 4, nib_track_to_bits(bits + (size_t)t * WOZ525_BLOCKS_PER_TRACK * A2_BLOCK_SIZE,
		                                 nib + (size_t)t * A2_NIB_TRACK_SIZE));   // bit count
		block += WOZ525_BLOCKS_PER_TRACK;
	}

	// CRC32 over everything after byte 12
	uint32_t crc = woz_crc32(woz + 12, WOZ525_SIZE - 12);
	wr_le32(woz + 8, crc);
	return WOZ525_SIZE;
}

size_t a2_dsk_to_woz525(uint8_t *woz, size_t woz_cap, const uint8_t *dsk)
{
	static uint8_t nib[A2_NIB_IMAGE_SIZE];
	a2_dsk_to_nib(nib, dsk);
	return a2_nib_to_woz525(woz, woz_cap, nib);
}

// Locate a chunk by id; returns pointer to its data and fills *out_size, or NULL.
static const uint8_t *woz_find_chunk(const uint8_t *woz, size_t size,
                                     const char *id, uint32_t *out_size)
{
	size_t pos = 12;
	while (pos + 8 <= size) {
		uint32_t csize = rd_le32(woz + pos + 4);
		if (memcmp(woz + pos, id, 4) == 0) {
			if (out_size) *out_size = csize;
			return woz + pos + 8;
		}
		pos += 8 + csize;
	}
	return NULL;
}

int a2_woz525_to_dsk(uint8_t *dsk, const uint8_t *woz, size_t woz_size)
{
	if (woz_disk_type(woz, woz_size) != 1) return 0;
	int ok = 1;
	for (int t = 0; t < A2_TRACKS_525; t++) {
		if (a2_woz525_decode_track_masked(woz, woz_size, t,
		                                  dsk + (size_t)t * A2_TRACK_SIZE, NULL) < A2_SECTORS_PER_TRACK)
			ok = 0;
	}
	return ok;
}

int a2_woz525_decode_track_masked(const uint8_t *woz, size_t woz_size, int track,
                                  uint8_t *track_out, uint16_t *valid_mask)
{
	if (valid_mask) *valid_mask = 0;
	if (woz_disk_type(woz, woz_size) != 1) return 0;
	const uint8_t *trks = woz_find_chunk(woz, woz_size, "TRKS", NULL);
	if (!trks || track < 0 || track >= A2_TRACKS_525) return 0;
	const uint8_t *e = trks + track * 8;
	uint16_t start_block = rd_le16(e + 0);
	uint16_t block_cnt   = rd_le16(e + 2);
	uint32_t bit_count   = rd_le32(e + 4);
	if (block_cnt == 0 || bit_count == 0) return 0;
	size_t off = (size_t)start_block * A2_BLOCK_SIZE;
	if (off + (size_t)block_cnt * A2_BLOCK_SIZE > woz_size ||
	    bit_count > (uint32_t)block_cnt * A2_BLOCK_SIZE * 8) return 0;

	uint8_t framed[A2_NIB_TRACK_SIZE + 3072];
	int n = frame_track(woz + off, bit_count, framed, (int)sizeof(framed));
	return decode_525_byte_stream(framed, n, n, track_out, valid_mask);
}

// Decode a single 5.25" track from a WOZ into dsk (143360) at track*4096.
int a2_woz525_decode_track(const uint8_t *woz, size_t woz_size, int track, uint8_t *dsk)
{
	if (track < 0 || track >= A2_TRACKS_525) return 0;
	return a2_woz525_decode_track_masked(woz, woz_size, track,
	                                     dsk + (size_t)track * A2_TRACK_SIZE, NULL);
}

// Map a WOZ file LBA (512-block index) to its track index, or -1 (header/unmapped).
// For 3.5" WOZ2 images, maps the TRKS entry back to its TMAP nt (0..159) so 400K
// single-sided disks (where TRKS 0..79 map to even Side-0 slots nt = 0,2,..,158)
// return the exact TMAP index expected by a2_woz35_decode_track_masked().
int a2_woz_track_for_lba(const uint8_t *woz, size_t woz_size, uint32_t lba)
{
	const uint8_t *trks = woz_find_chunk(woz, woz_size, "TRKS", NULL);
	if (!trks) return -1;
	int found = -1;
	for (int t = 0; t < 160; t++) {
		const uint8_t *e = trks + t * 8;
		uint16_t sb = rd_le16(e + 0);
		uint16_t bc = rd_le16(e + 2);
		if (bc == 0) continue;
		if (lba >= sb && lba < (uint32_t)sb + bc) { found = t; break; }
	}
	if (found < 0) return -1;
	if (woz_disk_type(woz, woz_size) == 2) {
		const uint8_t *tmap = woz_find_chunk(woz, woz_size, "TMAP", NULL);
		if (tmap) {
			for (int nt = 0; nt < 160; nt++) {
				if (tmap[nt] == (uint8_t)found) return nt;
			}
		}
	}
	return found;
}

// ===========================================================================
// 3.5" 800K Apple zoned GCR (PO <-> WOZ2)
// Algorithm ported from Clemens (clem_disk.c), itself from CiderPress Nibble35.
// ===========================================================================
#define NT35            160              // nib tracks (80 cyl x 2 sides)
#define TAG35           12               // tag bytes prepended to each sector

// physical sector position -> logical (ProDOS) sector, per speed region (2:1)
static const int phys_to_logical_35[5][16] = {
	{ 0, 6, 1, 7, 2, 8, 3, 9, 4, 10, 5, 11, -1, -1, -1, -1 },
	{ 0, 6, 1, 7, 2, 8, 3, 9, 4, 10, 5, -1, -1, -1, -1, -1 },
	{ 0, 5, 1, 6, 2, 7, 3, 8, 4,  9, -1, -1, -1, -1, -1, -1 },
	{ 0, 5, 1, 6, 2, 7, 3, 8, 4, -1, -1, -1, -1, -1, -1, -1 },
	{ 0, 4, 1, 5, 2, 6, 3, 7, -1, -1, -1, -1, -1, -1, -1, -1 },
};
static const int sectors_per_region_35[5] = { 12, 11, 10, 9, 8 };
static const int region_track_start_35[6] = { 0, 32, 64, 96, 128, 160 };

static int region_of_track(int nt)
{
	for (int r = 0; r < 5; r++)
		if (nt < region_track_start_35[r + 1]) return r;
	return 4;
}
// base ProDOS block index for nib track nt (cumulative sectors before it)
static int base_block_of_track(int nt)
{
	int base = 0;
	for (int k = 0; k < nt; k++) base += sectors_per_region_35[region_of_track(k)];
	return base;
}

// reverse 6-and-2 table (disk byte 0x80..0xFF -> 6-bit value; 0x80 = invalid)
static uint8_t from_gcr6[128];
static void init_from_gcr6(void)
{
	static int done = 0;
	if (done) return;
	memset(from_gcr6, 0x80, sizeof(from_gcr6));
	for (int i = 0; i < 0x40; i++) from_gcr6[gcr6_table[i] - 0x80] = (uint8_t)i;
	done = 1;
}
static inline uint8_t un62(uint8_t disk) { return (disk & 0x80) ? from_gcr6[disk - 0x80] : 0x80; }

// ---- bit writer (MSB-first), matching Clemens' bit ordering ----
typedef struct { uint8_t *buf; size_t cap; uint32_t bit; } BitW;
static void bw_bits(BitW *w, uint32_t val, int nbits)
{
	for (int i = nbits - 1; i >= 0; i--) {
		size_t byte = w->bit >> 3;
		int off = 7 - (int)(w->bit & 7);
		if (byte < w->cap) {
			if (val & (1u << i)) w->buf[byte] |= (1 << off);
			else                 w->buf[byte] &= ~(1 << off);
		}
		w->bit++;
	}
}
static inline void bw_byte(BitW *w, uint8_t v)   { bw_bits(w, v, 8); }
static inline void bw_sync(BitW *w, int cnt)     { for (int i = 0; i < cnt; i++) bw_bits(w, 0xFF, 10); }
static inline void bw_62(BitW *w, uint8_t v)     { bw_byte(w, gcr6_table[v & 0x3f]); }

// Encode one 512-byte sector's data field (12 tag + 512 data -> GCR + checksum).
static void encode_data_35(BitW *w, const uint8_t *buf)
{
	uint8_t s0[175], s1[175], s2[175];
	uint8_t data[524];
	unsigned chk[3] = { 0, 0, 0 };
	unsigned di = 0, si = 0;
	uint8_t v;

	memset(data, 0, TAG35);
	memcpy(data + TAG35, buf, 512);

	while (di < 524) {
		chk[0] = (chk[0] & 0xff) << 1;
		if (chk[0] & 0x100) chk[0]++;
		v = data[di++];
		chk[2] += v;
		if (chk[0] & 0x100) { chk[2]++; chk[0] &= 0xff; }
		s0[si] = (v ^ chk[0]) & 0xff;

		v = data[di++];
		chk[1] += v;
		if (chk[2] > 0xff) { chk[1]++; chk[2] &= 0xff; }
		s1[si] = (v ^ chk[2]) & 0xff;

		if (di < 524) {
			v = data[di++];
			chk[0] += v;
			if (chk[1] > 0xff) { chk[0]++; chk[1] &= 0xff; }
			s2[si] = (v ^ chk[1]) & 0xff;
			si++;
		}
	}
	s2[si++] = 0;

	for (unsigned i = 0; i < si; i++) {
		uint8_t top = ((s0[i] & 0xc0) >> 2) | ((s1[i] & 0xc0) >> 4) | ((s2[i] & 0xc0) >> 6);
		bw_62(w, top);
		bw_62(w, s0[i]);
		bw_62(w, s1[i]);
		if (i < si - 1) bw_62(w, s2[i]);
	}
	uint8_t top = ((chk[0] & 0xc0) >> 6) | ((chk[1] & 0xc0) >> 4) | ((chk[2] & 0xc0) >> 2);
	bw_62(w, top);
	bw_62(w, chk[2]);
	bw_62(w, chk[1]);
	bw_62(w, chk[0]);
}

// Decode one sector's 703-byte GCR data field + 2-byte DE AA epilogue (705 bytes)
// back to 512 bytes, validating all 4 trailing Sony GCR checksum bytes. 1 ok.
static int decode_data_35(const uint8_t *gcr, uint8_t *out512)
{
	uint8_t s0[175], s1[175], s2[175];
	const uint8_t *p = gcr;
	for (int i = 0; i < 175; i++) {
		uint8_t b = un62(*p++); if (b == 0x80) return 0;
		uint8_t r0 = un62(*p++); if (r0 == 0x80) return 0;
		uint8_t r1 = un62(*p++); if (r1 == 0x80) return 0;
		uint8_t r2 = 0;
		if (i < 174) { r2 = un62(*p++); if (r2 == 0x80) return 0; }
		s0[i] = (uint8_t)(((b << 2) & 0xc0) | r0);
		s1[i] = (uint8_t)(((b << 4) & 0xc0) | r1);
		s2[i] = (uint8_t)(((b << 6) & 0xc0) | r2);
	}
	uint8_t ctop = un62(*p++); if (ctop == 0x80) return 0;
	uint8_t c2   = un62(*p++); if (c2   == 0x80) return 0;
	uint8_t c1   = un62(*p++); if (c1   == 0x80) return 0;
	uint8_t c0   = un62(*p++); if (c0   == 0x80) return 0;
	if (p[0] != 0xde || p[1] != 0xaa) return 0;

	unsigned chk[3] = { 0, 0, 0 };
	uint8_t data[524];
	int di = 0;
	for (int i = 0; i < 175; i++) {
		chk[0] = (chk[0] & 0xff) << 1;
		if (chk[0] & 0x100) chk[0]++;
		uint8_t v0 = s0[i] ^ (chk[0] & 0xff);
		chk[2] += v0;
		if (chk[0] & 0x100) { chk[2]++; chk[0] &= 0xff; }
		data[di++] = v0;

		uint8_t v1 = s1[i] ^ (chk[2] & 0xff);
		chk[1] += v1;
		if (chk[2] >= 0x100) { chk[1]++; chk[2] &= 0xff; }
		data[di++] = v1;
		if (di == 524) break;

		uint8_t v2 = s2[i] ^ (chk[1] & 0xff);
		chk[0] += v2;
		if (chk[1] >= 0x100) { chk[0]++; chk[1] &= 0xff; }
		data[di++] = v2;
	}
	uint8_t got_c2 = (uint8_t)(((ctop << 2) & 0xc0) | c2);
	uint8_t got_c1 = (uint8_t)(((ctop << 4) & 0xc0) | c1);
	uint8_t got_c0 = (uint8_t)(((ctop << 6) & 0xc0) | c0);
	if (got_c0 != (chk[0] & 0xff) || got_c1 != (chk[1] & 0xff) || got_c2 != (chk[2] & 0xff))
		return 0;

	memcpy(out512, data + TAG35, 512);
	return 1;
}

// Exact Sony 3.5" hardware speed-zone track capacities (matching woz_floppy_controller.sv
// and flux_drive.v) so GS/OS single-revolution track formats overwrite the entire track
// without leaving tail ghost headers.
static const uint32_t zone_bits_35[5] = { 76928, 70592, 64192, 57856, 51456 };
#define GAP1_LEAD_SYNC_35 128
#define GAP3_SYNC_35      ((53 * 8) / 10)

static void encode_track_35(BitW *w, int nt, const uint8_t *po, int sides)
{
	int region = region_of_track(nt);
	int count = sectors_per_region_35[region];
	uint32_t target_bits = zone_bits_35[region];
	int ltrack = nt / 2;
	int side = nt % 2;
	int base = (sides == 1) ? (base_block_of_track(nt & ~1) / 2) : base_block_of_track(nt);
	uint8_t side_track64 = (uint8_t)((side << 5) | (ltrack >> 6));
	uint8_t fmt = (uint8_t)(((sides == 2) ? 0x20 : 0x00) | 0x2);   // 0x22=800K 2-sided, 0x02=400K 1-sided, interleave 2

	bw_byte(w, 0xff);
	bw_sync(w, GAP1_LEAD_SYNC_35);

	for (int phys = 0; phys < count; phys++) {
		int lsec = phys_to_logical_35[region][phys];
		const uint8_t *src = po + (size_t)(base + lsec) * 512;

		bw_byte(w, 0xff);
		// address field
		bw_byte(w, 0xd5); bw_byte(w, 0xaa); bw_byte(w, 0x96);
		bw_62(w, (uint8_t)ltrack);
		bw_62(w, (uint8_t)lsec);
		bw_62(w, side_track64);
		bw_62(w, fmt);
		bw_62(w, (uint8_t)(ltrack ^ lsec ^ side_track64 ^ fmt));
		bw_byte(w, 0xde); bw_byte(w, 0xaa); bw_byte(w, 0xff);
		bw_sync(w, 4);
		bw_byte(w, 0xff);
		// data field
		bw_byte(w, 0xd5); bw_byte(w, 0xaa); bw_byte(w, 0xad);
		bw_62(w, (uint8_t)lsec);            // spare byte
		encode_data_35(w, src);
		bw_byte(w, 0xde); bw_byte(w, 0xaa);
		if (phys + 1 < count) {
			bw_byte(w, 0xff); bw_byte(w, 0xff); bw_byte(w, 0xff);
			bw_sync(w, GAP3_SYNC_35);
		}
	}

	// Pad tail gap (GAP4 -> index seam) with 8-bit 0xFF + 10-bit self-sync bytes
	// to match the exact Sony speed-zone bit capacity.
	while (w->bit + 8 <= target_bits && ((target_bits - w->bit) % 10) != 0)
		bw_byte(w, 0xff);
	while (w->bit + 10 <= target_bits)
		bw_sync(w, 1);
	if (w->bit < target_bits)
		bw_bits(w, 0x3ff, (int)(target_bits - w->bit));
}

size_t a2_po_to_woz35_sized(uint8_t *woz, size_t woz_cap, const uint8_t *po, size_t po_len)
{
	if (po_len != A2_35_IMAGE_SIZE && po_len != A2_35_SS_IMAGE_SIZE) return 0;
	const int sides = (po_len == A2_35_SS_IMAGE_SIZE) ? 1 : 2;
	const size_t bits_start = 1536;          // block 3
	if (woz_cap < bits_start) return 0;
	memset(woz, 0, bits_start);

	// header
	memcpy(woz, "WOZ2", 4);
	woz[4] = 0xFF; woz[5] = 0x0A; woz[6] = 0x0D; woz[7] = 0x0A;

	// INFO chunk
	uint8_t *p = woz + 12;
	woz_put_chunk_hdr(p, "INFO", WOZ_INFO_LEN); p += 8;
	uint8_t *info = p;
	info[0] = 2; info[1] = 2;               // version, disk type 3.5"
	memset(info + 5, ' ', 32);
	memcpy(info + 5, "MiSTer IIgs easy-WOZ 3.5", 24);
	info[37] = (uint8_t)sides;               // 1 = 400K single-sided, 2 = 800K double-sided
	info[38] = 0;
	info[39] = 16;                           // bit timing (2us)
	p += WOZ_INFO_LEN;

	// TMAP chunk (800K: 1:1 for 160 tracks; 400K: Side 0 -> 0..79, Side 1 -> 0xFF unmapped)
	woz_put_chunk_hdr(p, "TMAP", WOZ_TMAP_LEN); p += 8;
	for (int i = 0; i < WOZ_TMAP_LEN; i++) {
		if (sides == 1)
			p[i] = (i & 1) ? 0xFF : (uint8_t)(i / 2);
		else
			p[i] = (uint8_t)i;
	}
	p += WOZ_TMAP_LEN;

	// TRKS chunk header (size filled after we know total BITS)
	uint8_t *trks_hdr = p;
	uint8_t *trk_dir = p + 8;
	memset(trk_dir, 0, WOZ_TRK_DIR);

	static uint8_t tmp[16 * 1024];
	int block = WOZ525_FIRST_BLOCK;
	int largest = 0;
	int trk_idx = 0;
	for (int nt = 0; nt < NT35; nt++) {
		if (sides == 1 && (nt & 1)) continue;
		memset(tmp, 0, sizeof(tmp));
		BitW w = { tmp, sizeof(tmp), 0 };
		encode_track_35(&w, nt, po, sides);
		uint32_t bits = w.bit;
		uint32_t bytes = (bits + 7) / 8;
		uint16_t blocks = (uint16_t)((bytes + A2_BLOCK_SIZE - 1) / A2_BLOCK_SIZE);
		size_t off = (size_t)block * A2_BLOCK_SIZE;
		if (off + (size_t)blocks * A2_BLOCK_SIZE > woz_cap) return 0;
		memset(woz + off, 0, (size_t)blocks * A2_BLOCK_SIZE);
		memcpy(woz + off, tmp, bytes);

		uint8_t *e = trk_dir + trk_idx * 8;
		trk_idx++;
		wr_le16(e + 0, (uint16_t)block);
		wr_le16(e + 2, blocks);
		wr_le32(e + 4, bits);
		block += blocks;
		if (blocks > largest) largest = blocks;
	}
	wr_le16(info + 44, (uint16_t)largest);    // largest track (now known)

	uint32_t trks_data_len = WOZ_TRK_DIR + (uint32_t)(block - WOZ525_FIRST_BLOCK) * A2_BLOCK_SIZE;
	woz_put_chunk_hdr(trks_hdr, "TRKS", trks_data_len);

	size_t total = (size_t)block * A2_BLOCK_SIZE;
	uint32_t crc = woz_crc32(woz + 12, total - 12);
	wr_le32(woz + 8, crc);
	return total;
}

size_t a2_po_to_woz35(uint8_t *woz, size_t woz_cap, const uint8_t *po)
{
	return a2_po_to_woz35_sized(woz, woz_cap, po, A2_35_IMAGE_SIZE);
}

int a2_woz35_decode_track_masked(const uint8_t *woz, size_t woz_size, int nt, uint8_t *track_out,
                                 int *base_block, int *block_count, uint16_t *valid_mask)
{
	if (valid_mask) *valid_mask = 0;
	init_from_gcr6();
	if (nt < 0 || nt >= NT35) return 0;
	uint32_t info_len = 0;
	const uint8_t *info = woz_find_chunk(woz, woz_size, "INFO", &info_len);
	int sides = (info && info_len >= 38 && info[37] == 1) ? 1 : 2;
	if (sides == 1 && (nt & 1)) {
		if (base_block)  *base_block = 0;
		if (block_count) *block_count = 0;
		return 0;
	}
	const uint8_t *tmap = woz_find_chunk(woz, woz_size, "TMAP", NULL);
	const uint8_t *trks = woz_find_chunk(woz, woz_size, "TRKS", NULL);
	if (!trks) return 0;

	int tidx = tmap ? tmap[nt] : nt;
	if (tidx == 0xff || tidx >= NT35) return 0;

	const uint8_t *e = trks + tidx * 8;
	uint16_t start_block = rd_le16(e + 0);
	uint16_t blk_cnt     = rd_le16(e + 2);
	uint32_t bit_count   = rd_le32(e + 4);
	if (blk_cnt == 0 || bit_count == 0) return 0;
	size_t off = (size_t)start_block * A2_BLOCK_SIZE;
	if (off + (size_t)blk_cnt * A2_BLOCK_SIZE > woz_size ||
	    bit_count > (uint32_t)blk_cnt * A2_BLOCK_SIZE * 8) return 0;

	uint8_t bytes[20 * 1024];
	int n = frame_track(woz + off, bit_count, bytes, (int)sizeof(bytes));
	int base = (sides == 1) ? (base_block_of_track(nt & ~1) / 2) : base_block_of_track(nt);
	int want = sectors_per_region_35[region_of_track(nt)];
	int exp_trk  = nt / 2;
	int exp_side = nt & 1;
	int got = 0;
	uint16_t seen = 0;

	int i = 0;
	while (i + 10 <= n && got < want) {
		if (bytes[i] == 0xd5 && bytes[i + 1] == 0xaa && bytes[i + 2] == 0x96) {
			uint8_t lt = un62(bytes[i + 3]);
			uint8_t ls = un62(bytes[i + 4]);
			uint8_t st = un62(bytes[i + 5]);
			uint8_t fm = un62(bytes[i + 6]);
			uint8_t xr = un62(bytes[i + 7]);
			int hdr_ok = (lt != 0x80 && ls != 0x80 && st != 0x80 && fm != 0x80 && xr != 0x80) &&
			             ((lt ^ ls ^ st ^ fm) == xr) &&
			             bytes[i + 8] == 0xde && bytes[i + 9] == 0xaa &&
			             ((int)(lt | ((st & 1) << 6)) == exp_trk) &&
			             ((int)((st >> 5) & 1) == exp_side) &&
			             (ls < (uint8_t)want);
			if (!hdr_ok) {
				i += 3;
				continue;
			}
			int j_lim = i + 80;
			if (j_lim > n - 4) j_lim = n - 4;
			int j = i + 10;
			int found_data = 0;
			while (j <= j_lim) {
				if (bytes[j] == 0xd5 && bytes[j + 1] == 0xaa && bytes[j + 2] == 0x96)
					break; // next address header arrived without data mark (torn GAP2)
				if (bytes[j] == 0xd5 && bytes[j + 1] == 0xaa && bytes[j + 2] == 0xad) {
					found_data = 1;
					break;
				}
				j++;
			}
			if (!found_data) {
				i = j;
				continue;
			}
			uint8_t dsec = un62(bytes[j + 3]);
			int dpos = j + 4;
			if (dsec == 0x80 || (dsec != ls && dsec != 0x3f) || dpos + 705 > n) {
				i = j + 3;
				continue;
			}
			if (!(seen & (uint16_t)(1U << ls))) {
				uint8_t sec[512];
				if (decode_data_35(bytes + dpos, sec)) {
					memcpy(track_out + (size_t)ls * 512, sec, 512);
					seen |= (uint16_t)(1U << ls);
					got++;
					i = dpos + 705;
				} else {
					i = j + 3;
				}
			} else {
				i = dpos + 705;
			}
		} else {
			i++;
		}
	}
	if (base_block)  *base_block = base;
	if (block_count) *block_count = want;
	if (valid_mask)  *valid_mask = seen;
	return got;
}

// Decode a single 3.5" track nt into po (409600 or 819200). Reports the ProDOS
// block range written via *base_block / *block_count.
int a2_woz35_decode_track(const uint8_t *woz, size_t woz_size, int nt, uint8_t *po,
                          int *base_block, int *block_count)
{
	if (nt < 0 || nt >= NT35) return 0;
	uint32_t info_len = 0;
	const uint8_t *info = woz_find_chunk(woz, woz_size, "INFO", &info_len);
	int sides = (info && info_len >= 38 && info[37] == 1) ? 1 : 2;
	if (sides == 1 && (nt & 1)) {
		if (base_block)  *base_block = 0;
		if (block_count) *block_count = 0;
		return 0;
	}
	int base = (sides == 1) ? (base_block_of_track(nt & ~1) / 2) : base_block_of_track(nt);
	return a2_woz35_decode_track_masked(woz, woz_size, nt, po + (size_t)base * 512,
	                                    base_block, block_count, NULL);
}

int a2_woz35_to_po(uint8_t *po, const uint8_t *woz, size_t woz_size)
{
	if (woz_disk_type(woz, woz_size) != 2) return 0;
	uint32_t info_len = 0;
	const uint8_t *info = woz_find_chunk(woz, woz_size, "INFO", &info_len);
	int sides = (info && info_len >= 38 && info[37] == 1) ? 1 : 2;
	int want_blocks = (sides == 1) ? (A2_35_SS_IMAGE_SIZE / 512) : (A2_35_IMAGE_SIZE / 512);
	int placed = 0;
	for (int nt = 0; nt < NT35; nt++)
		placed += a2_woz35_decode_track(woz, woz_size, nt, po, NULL, NULL);
	return placed == want_blocks ? 1 : 0;
}

// ===========================================================================
// classification
// ===========================================================================
DiskClass iigs_classify(const uint8_t *buf, size_t buf_len, size_t image_size,
                        const char *ext)
{
	// content probes first
	int wt = woz_disk_type(buf, buf_len);
	if (wt == 1) return DC_FLOPPY_525;
	if (wt == 2) return DC_FLOPPY_35;

	TwoMG m;
	if (buf_len >= 64 && twomg_parse(buf, image_size, &m)) {
		if (m.format == 2) return DC_FLOPPY_525;          // NIB payload
		if (m.data_len == A2_525_IMAGE_SIZE) return DC_FLOPPY_525;
		if (m.data_len == A2_35_IMAGE_SIZE || m.data_len == A2_35_SS_IMAGE_SIZE) return DC_FLOPPY_35;
		return DC_HDD;
	}

	if (buf_len >= 84 && dc42_probe(buf, image_size)) {
		uint32_t ds = rd_be32(buf + 0x40);
		if (ds == A2_35_IMAGE_SIZE || ds == A2_35_SS_IMAGE_SIZE) return DC_FLOPPY_35;
		return DC_HDD;
	}

	// bare images by size/extension
	if (ext_is_ascii(ext, "nib") || image_size == A2_NIB_IMAGE_SIZE) return DC_FLOPPY_525;
	if (buf_len >= image_size &&
	    a2_resolve_525_order(buf, image_size, ext) != A2_ORDER_UNKNOWN)
		return DC_FLOPPY_525;
	if (image_size == A2_525_IMAGE_SIZE &&
	    (ext_is_ascii(ext, "po") || ext_is_ascii(ext, "do") || ext_is_ascii(ext, "dsk")))
		return DC_FLOPPY_525;
	if (image_size == A2_35_IMAGE_SIZE || image_size == A2_35_SS_IMAGE_SIZE) return DC_FLOPPY_35;
	if (ext_is_ascii(ext, "hdv") || ext_is_ascii(ext, "po")) return DC_HDD;
	if (image_size > 0 && (image_size % A2_BLOCK_SIZE) == 0) return DC_HDD;
	return DC_UNKNOWN;
}
