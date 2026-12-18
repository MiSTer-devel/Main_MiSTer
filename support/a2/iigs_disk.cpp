// MiSTer integration glue for the Apple IIgs and Apple //e cores. See iigs_disk.h.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../../file_io.h"
#include "../../user_io.h"
#include "../../hardware.h"
#include "../../menu.h"

#include "iigs_fmt.h"
#include "iigs_disk.h"

// Per-slot serving state (only used for SD_TYPE_IIGS slots).
//   mode 0 = hard disk, raw blocks at hdr_off (2MG/DC42)
//   mode 1 = converted floppy, served from the in-memory WOZ buffer
static int        g_mode[16]    = {};
static int64_t    g_hdr_off[16]  = {};
static uint8_t   *g_woz[16]      = {};
static size_t     g_woz_sz[16]   = {};
// Converted-floppy write-back descriptor (mode 1):
static int        g_wb_ok[16]    = {};  // write-back supported (and file writable)
static int        g_wb_kind[16]  = {};  // 1 = 3.5", 2 = 5.25"
static int64_t    g_wb_off[16]   = {};  // header offset within the source file
static int        g_wb_order[16] = {};  // 5.25 source order: 0 = DOS, 1 = ProDOS
static int        g_wb_nib[16]   = {};  // 5.25 source is NIB (.nib / 2MG fmt 2): persist 6656B/track
static uint8_t   *g_dc42_pay[16] = {};  // 400K/800K DC42 payload mirror for header checksum write-back
static size_t     g_dc42_len[16] = {};  // 400K (409600) or 800K (819200) DC42 payload byte length

static int eqi(const char *a, const char *b) { return a && b && !strcasecmp(a, b); }

// Which Apple II host is running: 0 = none, 1 = Apple IIgs, 2 = Apple //e,
// 3 = Mac LC, whose Apple IIe card has the same WOZ engine.
static int a2_core_kind(void)
{
	const char *n = user_io_get_core_name();
	if (!n) return 0;
	if (!strcasecmp(n, "Apple-IIgs")) return 1;
	if (!strcasecmp(n, "Apple-II") && user_io_a2_woz_enabled()) return 2;  // checks confstr to work out if it's an older core build (needing legacy path)
	if (!strcasecmp(n, "MacLC") || !strcasecmp(user_io_get_core_name(1), "MacLC")) return 3;
	return 0;
}

// Slot kinds: 0 = hard disk; 1 = 3.5"; 2 = 5.25". -1 = not a slot we handle.
//   Apple IIgs (Apple-IIgs.sv): S0,S1,S7,S8 = hard disk; S2,S5 = 3.5"; S3,S6 = 5.25".
//   Apple //e  (Apple-II.sv):   S0,S2 = 5.25" (Disk II drives 1/2); S1 = hard disk.
//   Mac LC     (MacLC.sv):      S8,S9 = 5.25" (IIe card drives 1/2); the rest are the Mac's.
// The //e core's Disk II is the same WOZ engine as the IIgs's, so its floppy
// slots get the same treatment: native WOZ passed through, everything else
// converted to WOZ in memory.
static int slot_kind(int index)
{
	switch (a2_core_kind()) {
	case 1:
		if (index == 0 || index == 1 || index == 7 || index == 8) return 0; // Hard Disks 1-4 (S0,S1,S7,S8)
		if (index == 2 || index == 5) return 1;                             // 3.5" Drive 1 & Drive 2 (S2,S5)
		if (index == 3 || index == 6) return 2;                             // 5.25" Drive 1 & Drive 2 (S3,S6)
		return -1;
	case 2:
		if (index == 1) return 0;                 // HDD (slot 7)
		if (index == 0 || index == 2) return 2;   // 5.25" drive 1 / drive 2
		return -1;
	case 3:
		if (index == 8 || index == 9) return 2;   // IIe card 5.25" drives
		return -1;
	default:
		return -1;
	}
}

int iigs_is_core(void)
{
	return a2_core_kind() != 0;
}

static void reject(const char *msg)
{
	printf("IIgs: rejecting mount: %s\n", msg);
	InfoMessage(msg, 5000, "Wrong disk for slot");
}

void iigs_unmount(int index)
{
	if (index < 0 || index >= 16) return;
	if (g_woz[index])      { free(g_woz[index]);      g_woz[index] = NULL; }
	if (g_dc42_pay[index]) { free(g_dc42_pay[index]); g_dc42_pay[index] = NULL; }
	g_dc42_len[index] = 0;
	g_woz_sz[index] = 0;
	g_hdr_off[index] = 0;
	g_mode[index] = 0;
	g_wb_ok[index] = 0;
	g_wb_kind[index] = 0;
	g_wb_off[index] = 0;
	g_wb_order[index] = 0;
	g_wb_nib[index] = 0;
}

// Read the entire open image into a freshly malloc'd buffer (caller frees).
static uint8_t *read_all(fileTYPE *f, size_t *out_len)
{
	size_t n = (size_t)f->size;
	uint8_t *b = (uint8_t *)malloc(n ? n : 1);
	if (!b) return NULL;
	FileSeek(f, 0, SEEK_SET);
	size_t got = 0;
	while (got < n) {
		int r = FileReadAdv(f, b + got, n - got);
		if (r <= 0) break;
		got += (size_t)r;
	}
	FileSeek(f, 0, SEEK_SET);
	if (got != n) { free(b); return NULL; }
	*out_len = n;
	return b;
}

// Build a converted WOZ for a floppy slot. Returns malloc'd buffer + size, or
// NULL on failure. kind: 1 = 3.5", 2 = 5.25".
static uint8_t *build_woz(int kind, A2SectorOrder order_525,
						  const uint8_t *raw, size_t raw_len, size_t *out_sz)
{
	// Resolve the payload (strip 2MG/DC42 header) and its order.
	const uint8_t *pay = raw;
	size_t pay_len = raw_len;
	int order_prodos = 0, order_nib = 0;

	TwoMG m;
	DC42 d;
	if (twomg_parse(raw, raw_len, &m)) {
		pay = raw + m.data_offset;
		pay_len = m.data_len;
		order_prodos = (m.format == 1);
		order_nib    = (m.format == 2);
	} else if (dc42_parse(raw, raw_len, &d)) {
		pay = raw + 84;
		pay_len = d.data_size;
		order_prodos = 1;
	} else if (raw_len == A2_NIB_IMAGE_SIZE) {
		order_nib = 1;
	} else if (raw_len == A2_525_IMAGE_SIZE) {
		order_prodos = (order_525 == A2_ORDER_PRODOS);
	}

	if (kind == 1) {
		// 3.5": 400K single-sided or 800K double-sided ProDOS image
		if ((pay_len != A2_35_IMAGE_SIZE && pay_len != A2_35_SS_IMAGE_SIZE) || order_nib) return NULL;
		size_t cap = 2 * 1024 * 1024;
		uint8_t *woz = (uint8_t *)malloc(cap);
		if (!woz) return NULL;
		size_t n = a2_po_to_woz35_sized(woz, cap, pay, pay_len);
		if (!n) { free(woz); return NULL; }
		*out_sz = n;
		return woz;
	}

	// 5.25": produce a 140K DOS-order image, then encode to WOZ
	static uint8_t dsk[A2_525_IMAGE_SIZE];
	if (order_nib) {
		if (pay_len != A2_NIB_IMAGE_SIZE) return NULL;
		size_t cap = 512 * 1024;
		uint8_t *woz = (uint8_t *)malloc(cap);
		if (!woz) return NULL;
		size_t n = a2_nib_to_woz525(woz, cap, pay);
		if (!n) { free(woz); return NULL; }
		*out_sz = n;
		return woz;
	}
	if (pay_len != A2_525_IMAGE_SIZE) return NULL;
	if (order_prodos) a2_prodos_to_dos(dsk, pay);
	else              memcpy(dsk, pay, A2_525_IMAGE_SIZE);
	size_t cap = 512 * 1024;
	uint8_t *woz = (uint8_t *)malloc(cap);
	if (!woz) return NULL;
	size_t n = a2_dsk_to_woz525(woz, cap, dsk);
	if (!n) { free(woz); return NULL; }
	*out_sz = n;
	return woz;
}

int iigs_mount(int index, const char *name, fileTYPE *f, int *out_writable)
{
	if (!iigs_is_core()) return IIGS_PASSTHRU;
	int kind = slot_kind(index);
	if (kind < 0) return IIGS_PASSTHRU;

	iigs_unmount(index);

	uint8_t head[128];
	memset(head, 0, sizeof(head));
	size_t hn = f->size < (int)sizeof(head) ? (size_t)f->size : sizeof(head);
	FileSeek(f, 0, SEEK_SET);
	FileReadAdv(f, head, hn);
	FileSeek(f, 0, SEEK_SET);

	const char *dot = strrchr(name, '.');
	const char *ext = dot ? dot + 1 : NULL;
	int wt     = woz_disk_type(head, hn);
	int is_nib = (f->size == A2_NIB_IMAGE_SIZE);
	TwoMG m;
	DC42 d_dc42;
	int is_2mg = twomg_parse(head, f->size, &m);
	int is_dc42 = dc42_parse(head, f->size, &d_dc42);

	if (kind == 0) {
		// ----- hard-disk slot: permissive (any ProDOS-order block image) -----
		if (wt > 0)   { reject("Hard-disk slot needs a ProDOS block image, not a WOZ floppy."); return IIGS_REJECT; }
		if (is_nib)   { reject("Hard-disk slot needs a ProDOS block image, not a .nib floppy."); return IIGS_REJECT; }
		if (is_2mg && m.format != 1) { reject("This 2MG is DOS/NIB order; not a ProDOS hard-disk image."); return IIGS_REJECT; }
		if (eqi(ext, "do")) { reject("DOS-order disk — load it in a 5.25\" drive, not a hard disk."); return IIGS_REJECT; }

		int is_optical = eqi(ext, "iso") || eqi(ext, "cdr") || eqi(ext, "toast");
		int64_t off = 0;
		if (is_2mg)       off = m.data_offset;
		else if (is_dc42) off = 84;
		if (off == 0 && !is_optical) return IIGS_PASSTHRU;   // raw .po/.hdv/.img: generic path serves it

		int hdd_w        = (!is_optical && !is_dc42 && !(is_2mg && m.write_protected)) ? FileCanWrite(name) : 0;
		g_mode[index]    = 0;
		g_hdr_off[index] = off;
		g_wb_ok[index]   = hdd_w;
		if (is_2mg)       f->size = (int64_t)m.data_len;
		else if (is_dc42) f->size = (int64_t)d_dc42.data_size;
		*out_writable    = hdd_w;
		printf("IIgs: HDD slot %d, header offset %lld, payload %lld bytes, %s\n",
		       index, (long long)off, (long long)f->size, hdd_w ? "read-write" : "read-only");
		return IIGS_HANDLED;
	}

	// ----- floppy slot (kind 1 = 3.5", kind 2 = 5.25") -----
	if (wt > 0) {
		int want = (kind == 1) ? 2 : 1;
		if (wt != want) {
			reject(kind == 1 ? "That's a 5.25\" WOZ — use the 5.25\" drive."
			                 : "That's a 3.5\" WOZ — use the 3.5\" drive.");
			return IIGS_REJECT;
		}

		// A zip-backed file is a forward-only decompression stream: every
		// backward seek re-inflates from the start, which is far too slow for
		// the WOZ controller's random track access and breaks flux-timing
		// copy protection (e.g. Karateka). Load the WOZ verbatim into RAM and
		// serve from there — byte-for-byte identical, no conversion, so the
		// protection is preserved. Regular files keep fast random access via
		// the passthrough path below.
		if (f->zip) {
			size_t n = 0;
			uint8_t *buf = read_all(f, &n);
			if (!buf) { reject("Could not read the WOZ from the archive."); return IIGS_REJECT; }
			g_mode[index]   = 1;
			g_woz[index]    = buf;
			g_woz_sz[index] = n;
			g_wb_ok[index]  = 0;            // read-only: cannot write back into a zip
			f->size = (int64_t)n;
			*out_writable = 0;
			printf("IIgs: native WOZ from archive on slot %d -> RAM (%zu bytes), read-only\n", index, n);
			return IIGS_HANDLED;
		}

		return IIGS_PASSTHRU;   // native WOZ on a real file: serve directly
	}

	// Need to convert. Validate geometry up front for a clear message.
	DiskClass cls = iigs_classify(head, hn, f->size, ext);
	int want_cls = (kind == 1) ? DC_FLOPPY_35 : DC_FLOPPY_525;
	if (cls != want_cls) {
		reject(kind == 1 ? "3.5\" drive needs a 400K or 800K disk image."
		                 : "5.25\" drive needs a 140K disk image.");
		return IIGS_REJECT;
	}

	size_t raw_len = 0;
	uint8_t *raw = read_all(f, &raw_len);
	if (!raw) { reject("Could not read the disk image."); return IIGS_REJECT; }

	// Determine the write-back descriptor before consuming `raw`.
	int wb_off = 0, wb_order = (kind == 1) ? 1 : 0, wb_ok = 0, wb_nib = 0;
	size_t wb_dc42_len = 0;
	A2SectorOrder order_525 = A2_ORDER_UNKNOWN;
	TwoMG mm;
	DC42 dc;
	if (twomg_parse(raw, raw_len, &mm)) {
		wb_off = (int)mm.data_offset;
		if (mm.format == 2)      { wb_ok = 1; wb_nib = 1; }       // NIB payload: per-track re-nibblize
		else {
			wb_ok = 1;
			if (kind == 2) {
				order_525 = (mm.format == 1) ? A2_ORDER_PRODOS : A2_ORDER_DOS;
				wb_order = order_525;
			}
		}
		if (mm.write_protected) wb_ok = 0;
	} else if (dc42_parse(raw, raw_len, &dc)) {
		if (kind == 1 && dc.tag_size == 0 &&
		    (dc.data_size == A2_35_IMAGE_SIZE || dc.data_size == A2_35_SS_IMAGE_SIZE)) {
			wb_off      = 84;
			wb_ok       = 1;
			wb_dc42_len = dc.data_size;
		} else {
			wb_ok = 0;
		}
	} else if (raw_len == A2_NIB_IMAGE_SIZE) {
		wb_ok = 1; wb_nib = 1;                                    // .nib: per-track re-nibblize
	} else {
		wb_ok = 1;
		if (kind == 2) {
			order_525 = a2_resolve_525_order(raw, raw_len, ext);
			if (order_525 == A2_ORDER_UNKNOWN) {
				free(raw);
				reject("5.25\" conversion needs a 140K .po, .do, or .dsk image.");
				return IIGS_REJECT;
			}
			wb_order = order_525;
			printf("IIgs: 140K source order: %s\n",
			       order_525 == A2_ORDER_PRODOS ? "ProDOS" : "DOS");
		}
	}
	// Mac LC: converted images stay read-only until write-back is verified there.
	if (a2_core_kind() == 3 || !FileCanWrite(name)) wb_ok = 0;
	uint8_t *dc42_mirror = NULL;
	if (wb_ok && wb_dc42_len) {
		dc42_mirror = (uint8_t *)malloc(wb_dc42_len);
		if (dc42_mirror) memcpy(dc42_mirror, raw + 84, wb_dc42_len);
		else             { wb_ok = 0; wb_dc42_len = 0; }
	}

	size_t woz_sz = 0;
	uint8_t *woz = build_woz(kind, order_525, raw, raw_len, &woz_sz);
	free(raw);
	if (!woz) { if (dc42_mirror) free(dc42_mirror); reject("Could not convert this disk to WOZ."); return IIGS_REJECT; }
	if (!wb_ok && woz_sz >= 80) {
		woz[22] = 1;
		uint32_t crc = woz_crc32(woz + 12, woz_sz - 12);
		woz[8]  = (uint8_t)(crc & 0xff);
		woz[9]  = (uint8_t)((crc >> 8) & 0xff);
		woz[10] = (uint8_t)((crc >> 16) & 0xff);
		woz[11] = (uint8_t)((crc >> 24) & 0xff);
	}

	g_mode[index]    = 1;
	g_woz[index]     = woz;
	g_woz_sz[index]  = woz_sz;
	g_wb_ok[index]   = wb_ok;
	g_wb_kind[index] = kind;
	g_wb_off[index]  = wb_off;
	g_wb_order[index] = wb_order;
	g_wb_nib[index]  = wb_nib;
	g_dc42_pay[index] = dc42_mirror;
	g_dc42_len[index] = wb_dc42_len;
	f->size = (int64_t)woz_sz;            // core sees the WOZ size
	*out_writable = wb_ok;                // writable only if write-back is supported
	printf("IIgs: floppy slot %d converted to WOZ (%zu bytes), %s\n",
	       index, woz_sz,
	       wb_ok ? (wb_nib ? "read-write (nib write-back)" : "read-write (write-back)")
                : "read-only");
	return IIGS_HANDLED;
}

int iigs_sd_service(int disk, fileTYPE *f, int op, uint64_t lba, int sz, int ack)
{
	if (op == 2) iigs_write(disk, f, lba, ack);
	else if (op & 1) iigs_read(disk, f, lba, sz / 512, ack);
	else return -1;
	return 1;
}

void iigs_read(int disk, fileTYPE *f, uint64_t lba, uint32_t blks, int ack)
{
	// Serve the whole request, as the generic SD path does: the IIgs WOZ
	// controller asks for up to 32 blocks per track read. Blocks past the end
	// of the image are zero; a final partial block keeps the bytes it has
	// (WOZ1 images, e.g. Karateka, end with track data in a partial block).
	static uint8_t buf[UIO_BUFFER_SIZE];
	if (blks < 1) blks = 1;
	if (blks > sizeof(buf) / 512) blks = sizeof(buf) / 512;
	uint32_t sz = blks * 512;
	memset(buf, 0, sz);

	if (g_mode[disk] == 1) {
		uint64_t off = lba * 512;
		if (g_woz[disk] && off < g_woz_sz[disk]) {
			uint64_t n = g_woz_sz[disk] - off;
			memcpy(buf, g_woz[disk] + off, n < sz ? (size_t)n : sz);
		}
	} else {
		if (lba * 512 < (uint64_t)f->size &&
		    FileSeek(f, (int64_t)(lba * 512 + g_hdr_off[disk]), SEEK_SET)) {
			uint64_t rem = (uint64_t)f->size - lba * 512;
			int want = rem < sz ? (int)rem : (int)sz;
			int r = FileReadAdv(f, buf, want);
			if (r < 0) memset(buf, 0, sz);
		}
	}
	EnableIO();
	spi_w(UIO_SECTOR_RD | ack);
	spi_block_write(buf, user_io_get_width(), sz);
	DisableIO();
}

void iigs_write(int disk, fileTYPE *f, uint64_t lba, int ack)
{
	uint8_t chunk[512];
	EnableIO();
	spi_w(UIO_SECTOR_WR | ack);
	spi_block_read(chunk, user_io_get_width(), 512);
	DisableIO();

	if (g_mode[disk] == 0) {
		// Hard disk: write straight back to the file at the header offset.
		if (g_wb_ok[disk] && (lba + 1) * 512 <= (uint64_t)f->size &&
		    FileSeek(f, (int64_t)(lba * 512 + g_hdr_off[disk]), SEEK_SET))
			FileWriteAdv(f, chunk, 512);
		return;
	}

	// Converted floppy: update the in-memory WOZ, then (if write-back is
	// supported) decode the affected track and persist it to the source image.
	uint64_t off = lba * 512;
	if (g_woz[disk] && off + 512 <= g_woz_sz[disk]) memcpy(g_woz[disk] + off, chunk, 512);
	if (!g_wb_ok[disk]) return;

	int t = a2_woz_track_for_lba(g_woz[disk], g_woz_sz[disk], (uint32_t)lba);
	if (t < 0) return;   // header block (TMAP/TRKS dir) — nothing to persist

	if (g_wb_kind[disk] == 1) {
		// 3.5": decode into a per-track buffer (no cross-disk static array!) and
		// persist only sectors whose GCR checksums decoded validly.
		uint8_t trk_po[12 * 512];
		int base = 0, cnt = 0;
		uint16_t valid_mask = 0;
		int got = a2_woz35_decode_track_masked(g_woz[disk], g_woz_sz[disk], t,
		                                       trk_po, &base, &cnt, &valid_mask);
		bool wrote_any = false;
		if (cnt > 0 && got == cnt) {
			if (FileSeek(f, g_wb_off[disk] + (int64_t)base * 512, SEEK_SET)) {
				FileWriteAdv(f, trk_po, (size_t)cnt * 512);
				wrote_any = true;
			}
			if (g_dc42_pay[disk] && (size_t)(base + cnt) * 512 <= g_dc42_len[disk])
				memcpy(g_dc42_pay[disk] + (size_t)base * 512, trk_po, (size_t)cnt * 512);
		} else if (got > 0) {
			for (int s = 0; s < cnt; s++) {
				if ((valid_mask >> s) & 1U) {
					if (FileSeek(f, g_wb_off[disk] + (int64_t)(base + s) * 512, SEEK_SET)) {
						FileWriteAdv(f, trk_po + (size_t)s * 512, 512);
						wrote_any = true;
					}
					if (g_dc42_pay[disk] && (size_t)(base + s + 1) * 512 <= g_dc42_len[disk])
						memcpy(g_dc42_pay[disk] + (size_t)base * 512 + (size_t)s * 512, trk_po + (size_t)s * 512, 512);
				}
			}
		}
		if (wrote_any && g_dc42_pay[disk] && g_dc42_len[disk]) {
			uint32_t csum = dc42_checksum(g_dc42_pay[disk], g_dc42_len[disk]);
			uint8_t be[4] = {
				(uint8_t)((csum >> 24) & 0xff), (uint8_t)((csum >> 16) & 0xff),
				(uint8_t)((csum >>  8) & 0xff), (uint8_t)(csum & 0xff)
			};
			if (FileSeek(f, 0x48, SEEK_SET))
				FileWriteAdv(f, be, 4);
		}
	} else {
		// 5.25": decode into a per-track DOS-order buffer and persist only
		// checksum-valid sectors in the detected source order.
		uint8_t trk_dos[A2_TRACK_SIZE];
		uint16_t valid_mask = 0;
		int got = a2_woz525_decode_track_masked(g_woz[disk], g_woz_sz[disk], t,
		                                        trk_dos, &valid_mask);
		if (g_wb_nib[disk]) {
			if (got == A2_SECTORS_PER_TRACK) {
				uint8_t nibtrk[A2_NIB_TRACK_SIZE];
				a2_dsk_track_to_nib(nibtrk, trk_dos, t);
				if (FileSeek(f, g_wb_off[disk] + (int64_t)t * A2_NIB_TRACK_SIZE, SEEK_SET))
					FileWriteAdv(f, nibtrk, A2_NIB_TRACK_SIZE);
			}
		} else if (got == A2_SECTORS_PER_TRACK) {
			uint8_t out[A2_TRACK_SIZE];
			if (g_wb_order[disk] == 1)
				a2_dos_track_to_prodos(out, trk_dos);
			else
				memcpy(out, trk_dos, A2_TRACK_SIZE);
			if (FileSeek(f, g_wb_off[disk] + (int64_t)t * A2_TRACK_SIZE, SEEK_SET))
				FileWriteAdv(f, out, A2_TRACK_SIZE);
		} else if (got > 0) {
			for (int fs = 0; fs < A2_SECTORS_PER_TRACK; fs++) {
				if (!((valid_mask >> fs) & 1U)) continue;
				int dst_sec = (g_wb_order[disk] == 1) ? a2_dos_sector_to_prodos(fs) : fs;
				if (dst_sec < 0) continue;
				int64_t sec_off = g_wb_off[disk] + (int64_t)t * A2_TRACK_SIZE +
				                  (int64_t)dst_sec * A2_SECTOR_SIZE;
				if (FileSeek(f, sec_off, SEEK_SET))
					FileWriteAdv(f, trk_dos + (size_t)fs * A2_SECTOR_SIZE, A2_SECTOR_SIZE);
			}
		}
	}
}

char is_apple2()
{
	static int is_apple2_type = 0;
	if (!is_apple2_type) is_apple2_type = strcasecmp(user_io_get_core_name(1), "Apple-II") ? 2 : 1;
	return (is_apple2_type == 1);
}
