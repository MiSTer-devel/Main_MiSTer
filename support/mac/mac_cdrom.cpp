// Mac CD-ROM slot: CUE/CHD/raw-sector image translation to the flat
// 2048-byte-sector virtual disc, plus the TOC/audio windows (see mac_cdrom.h).

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <dirent.h>

#include "../../file_io.h"
#include "../../user_io.h"
#include "../../hardware.h"
#include "../chd/mister_chd.h"
#include "mac.h"
#include "mac_cdrom_resp.h"
#include "mac_cdrom_play.h"

static const uint32_t RAW_CACHE_FRAMES = 8;

struct mac_cdrom_state
{
	int      active;       // MAC_CDROM_HANDLED mount live on this slot
	int      is_chd;

	toc_t    toc;          // full track table, disc-LBA space (no +150)
	mac_cd_toc mtoc;
	uint8_t *hunkbuf;      // chd hunk cache
	int      hunknum;

	int      trk;          // index of the served data track in toc.tracks[]
	int      multi_data;   // >1 data tracks: serve all data tracks in disc-LBA space
	uint32_t data_soff;    // user-data byte offset inside the data track's raw sector
	uint64_t sectors;      // virtual 2048-byte sector count (data track length)

	uint8_t  tocblob[MAC_CDROM_TOC_BLKS * 512];   // staged TOC blob (see mac_cdrom.h)

	// 8-frame (18.8 KB) raw sector read-ahead cache for BIN/CUE data reads
	uint8_t  rcache[RAW_CACHE_FRAMES * 2352];
	int      rcache_trk;
	int      rcache_base;
	uint32_t rcache_cnt;

	// one-frame audio cache: the RTL reads a 2352-byte frame as five
	// 512-byte blocks; decode/seek once per frame, not per block
	uint8_t  aframe[2352];
	int64_t  aframe_lba;
};

static mac_cdrom_state cd = {};

static mac_cd_play play;
static int         play_inited;
static uint32_t    last_sectors;

static mac_cd_play *P(void)
{
	if (!play_inited) { mac_cd_play_init(&play); play_inited = 1; }
	return &play;
}

static char     rp_path[1024];
static uint32_t rp_timer;
static int      rp_armed;
static int      rp_firing;      // reentrancy guard: the repulse's own mount
static uint32_t rp_data_reads;  // data-window fills since attach

static uint32_t layout_data_off(int is_mode2, uint32_t sec_size)
{
	if (sec_size == 2048) return 0;
	if (sec_size == 2336) return 8;              // MODE2 form1 (no sync/header)
	return is_mode2 ? 24 : 16;                   // 2352 raw: sync+header(+subheader)
}

void mac_cdrom_unmount(int index)
{
	if (index != mac_cdrom_slot()) return;
	if (cd.is_chd && cd.toc.chd_f) chd_close(cd.toc.chd_f);
	for (int i = 0; i < cd.toc.last; i++)
		if (cd.toc.tracks[i].f.opened()) FileClose(&cd.toc.tracks[i].f);
	if (cd.hunkbuf) free(cd.hunkbuf);
	memset(&cd, 0, sizeof(cd));
	cd.rcache_trk = -1;
	cd.aframe_lba = -1;
	mac_cd_play_set_toc(P(), NULL);
}

uint64_t mac_cdrom_size(int index)
{
	if (!mac_cdrom_active(index)) return 0;
	return cd.sectors * 2048ULL;
}

int mac_cdrom_active(int index)
{
	return index == mac_cdrom_slot() && cd.active;
}

// ---- TOC blob ------------------

static void build_toc_blob(void)
{
	mac_cd_toc *t = &cd.mtoc;
	memset(t, 0, sizeof(*t));
	t->n = (cd.toc.last > MAC_CD_MAX_TRACKS) ? MAC_CD_MAX_TRACKS : cd.toc.last;
	for (int i = 0; i < t->n; i++)
	{
		t->ctrl[i]   = (cd.toc.tracks[i].type == TT_CDDA) ? 0x10 : 0x14;  // ctrl/adr
		t->start[i]  = (uint32_t)cd.toc.tracks[i].start;
		t->pregap[i] = (uint32_t)cd.toc.tracks[i].pregap;
	}
	t->leadout  = (uint32_t)cd.toc.end;
	t->data_trk = cd.trk;

	mac_cd_build_blob(t, cd.tocblob);
	if (!is_mac_scsi_optimized())
	{
		cd.tocblob[4]  = 1;
		cd.tocblob[12] = 0;
	}
}

static void log_toc(const char *src)
{
	printf("Mac CD: %s, %d track(s), leadout %d, data track %d (%llu sectors)\n",
	       src, cd.toc.last, cd.toc.end, cd.trk + 1, (unsigned long long)cd.sectors);
	for (int i = 0; i < cd.toc.last; i++)
		printf("Mac CD:   track %2d %s start %6d end %6d raw %4d pregap %d\n",
		       i + 1, cd.toc.tracks[i].type == TT_CDDA ? "audio" : "data ",
		       cd.toc.tracks[i].start, cd.toc.tracks[i].end,
		       cd.toc.tracks[i].sector_size, cd.toc.tracks[i].pregap);
}

static int finish_mount(const char *src)
{
	cd.trk = -1;
	int data_tracks = 0;
	int last_data_end = 0;
	for (int i = 0; i < cd.toc.last; i++)
	{
		if (cd.toc.tracks[i].type != TT_CDDA)
		{
			if (cd.trk < 0) cd.trk = i;
			if (cd.toc.tracks[i].end > last_data_end)
				last_data_end = cd.toc.tracks[i].end;
			data_tracks++;
		}
	}
	cd.multi_data = (data_tracks > 1);
	if (cd.trk < 0)
	{
		// Audio-only disc: still a valid mount (the core CHECKs data READs).
		// Capacity must stay non-zero — scsi.v gates presence on |img_blocks.
		cd.data_soff = 0;
		cd.sectors   = (uint64_t)cd.toc.end;
	}
	else
	{
		cd.data_soff = layout_data_off(cd.toc.tracks[cd.trk].type == TT_MODE2,
		                               cd.toc.tracks[cd.trk].sector_size);
		cd.sectors   = cd.multi_data ? (uint64_t)last_data_end
		                             : (uint64_t)(cd.toc.tracks[cd.trk].end - cd.toc.tracks[cd.trk].start);
	}
	cd.rcache_trk = -1;
	cd.rcache_cnt = 0;
	cd.aframe_lba = -1;
	build_toc_blob();
	last_sectors = (uint32_t)cd.sectors;
	mac_cd_play_set_toc(P(), &cd.mtoc);
	log_toc(src);
	return MAC_CDROM_HANDLED;
}

// ---- chd ------------------

static int mount_chd(const char *name)
{
	memset(&cd.toc, 0, sizeof(cd.toc));
	if (mister_load_chd(name, &cd.toc) != CHDERR_NONE || !cd.toc.chd_f)
	{
		printf("Mac CD: failed to load chd %s\n", name);
		return MAC_CDROM_REJECT;
	}
	cd.hunkbuf = (uint8_t *)malloc(cd.toc.chd_hunksize);
	if (!cd.hunkbuf) return MAC_CDROM_REJECT;
	cd.hunknum = -1;
	cd.is_chd  = 1;
	for (int i = 0; i < cd.toc.last; i++)
	{
		int pg = cd.toc.tracks[i].indexes[1];
		if (i > 0 && pg > 0 && cd.toc.tracks[i - 1].end == cd.toc.tracks[i].start)
			cd.toc.tracks[i - 1].end -= pg;
		cd.toc.tracks[i].pregap = pg;
	}
	return finish_mount("chd");
}

// ---- cue + bin ------------------

static const uint8_t cd_raw_sync[12] =
	{ 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0 };

static const char *cue_file_basename(const char *s)
{
	const char *bn = s;
	for (; *s; s++)
		if (*s == '/' || *s == '\\') bn = s + 1;
	return bn;
}

static int parse_cue_file_line(char *line, char *bn_out, size_t bn_sz)
{
	char *p = line + 4;
	while (*p == ' ' || *p == '\t') p++;

	const char *raw_name = NULL;
	const char *tail     = NULL;
	if (*p == '"')
	{
		char *q2 = strchr(p + 1, '"');
		if (!q2 || (q2 - p) <= 1) return 0;
		*q2 = 0;
		raw_name = p + 1;
		tail     = q2 + 1;
	}
	else
	{
		char *sp = p;
		while (*sp && *sp != ' ' && *sp != '\t') sp++;
		if (sp == p || !*sp) return 0;
		*sp = 0;
		raw_name = p;
		tail     = sp + 1;
	}
	if (!strcasestr(tail, "BINARY") && !strcasestr(tail, "MOTOROLA")) return 0;

	const char *bn = cue_file_basename(raw_name);
	if (!*bn) return 0;
	snprintf(bn_out, bn_sz, "%s", bn);
	return 1;
}

static int open_cue_bin(fileTYPE *out, const char *cue_path, const char *bn)
{
	char fpath[1024] = {};
	strncpy(fpath, cue_path, sizeof(fpath) - 1);
	char *slash = strrchr(fpath, '/');
	if (slash) snprintf(slash + 1, sizeof(fpath) - (size_t)(slash + 1 - fpath), "%s", bn);
	else       snprintf(fpath, sizeof(fpath), "%s", bn);

	if (FileOpen(out, fpath)) return 1;

	// Case-insensitive directory fallback for DOS/Windows CUE sheets.
	char dir_rel[1024] = {};
	if (slash)
	{
		size_t dlen = (size_t)(slash - fpath);
		if (dlen < sizeof(dir_rel)) memcpy(dir_rel, fpath, dlen);
	}
	DIR *d = opendir(getFullPath(dir_rel));
	if (!d) return 0;

	int ok = 0;
	struct dirent *de;
	while ((de = readdir(d)) != NULL)
	{
		if (!strcasecmp(de->d_name, bn))
		{
			char cand[1024] = {};
			if (dir_rel[0]) snprintf(cand, sizeof(cand), "%s/%s", dir_rel, de->d_name);
			else            snprintf(cand, sizeof(cand), "%s", de->d_name);
			ok = FileOpen(out, cand);
			break;
		}
	}
	closedir(d);
	return ok;
}

static uint32_t msf_field(const char *line)
{
	int m = 0, s = 0, f = 0;
	if (sscanf(line, "%*s %*d %d:%d:%d", &m, &s, &f) != 3) return 0;
	return (uint32_t)(m * 60 + s) * 75 + f;
}

static int probe_pvd(fileTYPE *f, uint32_t sec_size, uint32_t off);

static int track1_frame0_is_lba0(fileTYPE *f, uint32_t sec_size, uint32_t off)
{
	// ECMA-130 raw 2352-byte data frame 0 carries sync + BCD MSF 00:02:00 when
	// the file begins directly at disc LBA 0 (covers non-ISO9660 HFS/APM/BFS discs).
	if (sec_size == 2352)
	{
		uint8_t hdr[16] = {};
		if (FileSeek(f, 0, SEEK_SET) && FileReadAdv(f, hdr, sizeof(hdr)) == (int)sizeof(hdr))
		{
			if (!memcmp(hdr, cd_raw_sync, sizeof(cd_raw_sync)))
				return (hdr[12] == 0x00 && hdr[13] == 0x02 && hdr[14] == 0x00);
		}
	}
	if (probe_pvd(f, sec_size, off)) return 1;

	// Non-ISO9660 cooked tracks: check Apple Driver Descriptor Map ("ER") or BFS superblock.
	uint8_t blk0[560] = {};
	if (FileSeek(f, off, SEEK_SET) && FileReadAdv(f, blk0, sizeof(blk0)) == (int)sizeof(blk0))
	{
		if (blk0[0] == 'E' && blk0[1] == 'R') return 1;
		if (!memcmp(blk0 + 32, "BFS1", 4) || !memcmp(blk0 + 32, "1SFB", 4)) return 1;
		if (!memcmp(blk0 + 544, "BFS1", 4) || !memcmp(blk0 + 544, "1SFB", 4)) return 1;
	}
	return 0;
}

static int mount_cue(const char *name)
{
	fileTYPE cue = {};
	if (!FileOpen(&cue, name)) return MAC_CDROM_REJECT;
	int sz = cue.size > 65535 ? 65535 : (int)cue.size;
	char *txt = (char *)malloc(sz + 1);
	if (!txt) { FileClose(&cue); return MAC_CDROM_REJECT; }
	FileReadAdv(&cue, txt, sz);
	FileClose(&cue);
	txt[sz] = 0;

	toc_t *t = &cd.toc;
	char fbin[512] = {};          // current FILE basename, resolved next to the cue
	uint64_t fsize = 0;           // its byte size (from the first track's open)
	uint32_t file_base = 0;       // disc LBA of the current FILE's frame 0
	uint32_t synth = 0;           // accumulated synthesized (PREGAP cmd) frames
	uint32_t pending_pregap = 0;
	int      cur_type = -1, cur_m2 = 0;
	uint32_t cur_ss = 0;
	int      index0 = -1;
	int      prev_in_file = -1;   // toc index of the last finalized track of this FILE
	int      bad = 0;

	char *line = strtok(txt, "\r\n");
	while (line && !bad)
	{
		if ((uint8_t)line[0] == 0xEF && (uint8_t)line[1] == 0xBB && (uint8_t)line[2] == 0xBF)
			line += 3;
		while (*line == ' ' || *line == '\t') line++;

		if (!strncasecmp(line, "FILE", 4) && (line[4] == ' ' || line[4] == '\t'))
		{
			// close out the prior FILE: its last track runs to file end
			if (prev_in_file >= 0)
			{
				cd_track_t *p = &t->tracks[prev_in_file];
				uint32_t ffr = (uint32_t)(fsize / p->sector_size);
				uint32_t infile1 = (uint32_t)(p->start + p->offset); // in-file frame of its INDEX 01
				p->end = p->start + (ffr > infile1 ? ffr - infile1 : 0);
				file_base = p->end - synth;   // next file starts here (disc = file frames + synth)
			}
			if (!parse_cue_file_line(line, fbin, sizeof(fbin)))
			{
				printf("Mac CD: cue FILE unsupported: %s\n", line);
				bad = 1; break;
			}
			fsize = 0;
			prev_in_file = -1;
		}
		else if (!strncasecmp(line, "TRACK", 5))
		{
			if (t->last >= 99) break;
			cur_type = -1; cur_m2 = 0; cur_ss = 0; index0 = -1;
			if      (strcasestr(line, "AUDIO"))      { cur_type = TT_CDDA;  cur_ss = 2352; }
			else if (strcasestr(line, "MODE1/2352")) { cur_type = TT_MODE1; cur_ss = 2352; }
			else if (strcasestr(line, "MODE1/2048")) { cur_type = TT_MODE1; cur_ss = 2048; }
			else if (strcasestr(line, "MODE2/2352")) { cur_type = TT_MODE2; cur_ss = 2352; cur_m2 = 1; }
			else if (strcasestr(line, "MODE2/2336")) { cur_type = TT_MODE2; cur_ss = 2336; cur_m2 = 1; }
			else { printf("Mac CD: cue TRACK unsupported: %s\n", line); bad = 1; }
		}
		else if (!strncasecmp(line, "PREGAP", 6))
		{
			int m = 0, s = 0, f = 0;
			if (sscanf(line, "%*s %d:%d:%d", &m, &s, &f) == 3)
				pending_pregap += (uint32_t)(m * 60 + s) * 75 + f;
		}
		else if (!strncasecmp(line, "INDEX", 5) && cur_type >= 0)
		{
			int idx = 0;
			sscanf(line, "%*s %d", &idx);
			if (idx == 0) index0 = (int)msf_field(line);
			else if (idx == 1)
			{
				uint32_t index1 = msf_field(line);
				cd_track_t *k = &t->tracks[t->last];
				memset(k, 0, sizeof(*k));
				if (!fbin[0] || !open_cue_bin(&k->f, name, fbin))
				{
					printf("Mac CD: cue references missing bin: %s\n", fbin[0] ? fbin : "?");
					bad = 1; break;
				}
				if (!fsize) fsize = k->f.size;

				// Track 1 PREGAP is the standard 00:00:00..00:01:74 lead-in pause prior to disc LBA 0.
				if (t->last > 0) synth += pending_pregap;
				k->type        = (TrackType)cur_type;
				k->sector_size = (int)cur_ss;
				k->start       = (int)(file_base + synth + index1);
				k->offset      = (int)index1 - k->start;   // source_frame = disc_lba + offset
				k->pregap      = (int)((index0 >= 0 ? index1 - (uint32_t)index0 : 0) + (t->last > 0 ? pending_pregap : 0));
				k->indexes[0]  = (index0 >= 0) ? index0 : (int)index1;
				k->indexes[1]  = (int)index1;
				k->index_num   = 2;
				pending_pregap = 0;

				// Some CUE dumpers emit INDEX 00 00:00:00 / INDEX 01 00:02:00 on
				// TRACK 01 even when file frame 0 is already disc LBA 0 (MSF 00:02:00).
				if (t->last == 0 && cur_type != TT_CDDA && file_base == 0 && synth == 0 &&
				    index0 == 0 && index1 == 150 &&
				    track1_frame0_is_lba0(&k->f, cur_ss, layout_data_off(cur_m2, cur_ss)))
				{
					k->start  = 0;
					k->offset = 0;
					k->pregap = 0;
				}

				// prior track in the same FILE ends where this track's gap begins
				if (prev_in_file >= 0)
				{
					cd_track_t *p = &t->tracks[prev_in_file];
					uint32_t bound = (index0 >= 0) ? (uint32_t)index0 : index1;  // in-file frames
					uint32_t p_in1 = (uint32_t)(p->start + p->offset);
					p->end = p->start + (bound > p_in1 ? bound - p_in1 : 0);
				}
				prev_in_file = t->last;
				t->last++;
				(void)cur_m2;
			}
		}
		line = strtok(NULL, "\r\n");
	}
	free(txt);

	// close out the final FILE
	if (!bad && prev_in_file >= 0)
	{
		cd_track_t *p = &t->tracks[prev_in_file];
		uint32_t ffr = (uint32_t)(fsize / p->sector_size);
		uint32_t infile1 = (uint32_t)(p->start + p->offset);
		p->end = p->start + (ffr > infile1 ? ffr - infile1 : 0);
	}
	if (bad || !t->last)
	{
		for (int i = 0; i < t->last; i++)
			if (t->tracks[i].f.opened()) FileClose(&t->tracks[i].f);
		memset(&cd.toc, 0, sizeof(cd.toc));
		if (!bad) printf("Mac CD: cue parse found no tracks (%s)\n", name);
		return MAC_CDROM_REJECT;
	}
	t->end = t->tracks[t->last - 1].end;
	return finish_mount("cue");
}

// ---- raw bin/iso probe -------------------------------------------------------

static int probe_pvd(fileTYPE *f, uint32_t sec_size, uint32_t off)
{
	uint8_t pvd[8];
	if (!FileSeek(f, (uint64_t)16 * sec_size + off, SEEK_SET)) return 0;
	if (FileReadAdv(f, pvd, sizeof(pvd)) != sizeof(pvd)) return 0;
	// ISO9660 PVD or High Sierra SVD magic
	if (pvd[0] == 1 && !memcmp(pvd + 1, "CD001", 5)) return 1;
	if (!memcmp(pvd, "\x01\x43\x44\x52\x4f\x4d", 6)) return 1;  // "\1CDROM" (HSF at +8 handled loosely)
	return 0;
}

static int mount_raw(const char *name)
{
	cd_track_t *k = &cd.toc.tracks[0];
	if (!FileOpen(&k->f, name)) return MAC_CDROM_REJECT;

	static const struct { uint32_t ss, off; int m2; } cand[] = {
		{ 2048,  0, 0 },   // flat user data (ISO/TOAST/2048-bin)
		{ 2352, 16, 0 },   // MODE1 raw
		{ 2336,  8, 1 },   // MODE2 form1 (no sync)
		{ 2352, 24, 1 },   // MODE2 raw
	};
	int found = -1;
	for (unsigned i = 0; i < sizeof(cand) / sizeof(cand[0]); i++)
	{
		if (probe_pvd(&k->f, cand[i].ss, cand[i].off)) { found = (int)i; break; }
	}

	if (found < 0)
	{
		// No PVD (pure-HFS/APM/BFS disc). Sync pattern at byte 0 => raw 2352;
		// inspect mode byte 15 to select Mode 1 (+16) vs XA Mode 2 Form 1 (+24).
		uint8_t hdr[16] = {};
		FileSeek(&k->f, 0, SEEK_SET);
		FileReadAdv(&k->f, hdr, sizeof(hdr));
		if (!memcmp(hdr, cd_raw_sync, sizeof(cd_raw_sync)))
			found = (hdr[15] == 2) ? 3 : 1;
	}

	if (found < 0) found = 0;
	if (found == 0 && !is_mac_scsi_optimized())
	{
		// flat 2048: the generic sd_image path serves it byte-for-byte
		FileClose(&k->f);
		return MAC_CDROM_PASSTHRU;
	}

	k->type        = cand[found].m2 ? TT_MODE2 : TT_MODE1;
	k->sector_size = (int)cand[found].ss;
	k->start       = 0;
	k->offset      = 0;
	k->end         = (int)(k->f.size / k->sector_size);
	k->indexes[0]  = k->indexes[1] = 0;
	k->index_num   = 2;
	cd.toc.last    = 1;
	cd.toc.end     = k->end;
	return finish_mount("raw image");
}

// ---- entry points ------------------------------------------------------------

static int cue_references_bin(const char *cue_rel, const char *bin_base)
{
	fileTYPE cue = {};
	if (!FileOpen(&cue, cue_rel)) return 0;
	int sz = cue.size > 65535 ? 65535 : (int)cue.size;
	char *txt = (char *)malloc(sz + 1);
	if (!txt) { FileClose(&cue); return 0; }
	FileReadAdv(&cue, txt, sz);
	FileClose(&cue);
	txt[sz] = 0;

	int hit = 0;
	char bn[512];
	char *line = strtok(txt, "\r\n");
	while (line)
	{
		if ((uint8_t)line[0] == 0xEF && (uint8_t)line[1] == 0xBB && (uint8_t)line[2] == 0xBF)
			line += 3;
		while (*line == ' ' || *line == '\t') line++;
		if (!strncasecmp(line, "FILE", 4) && (line[4] == ' ' || line[4] == '\t') &&
		    parse_cue_file_line(line, bn, sizeof(bn)))
		{
			if (!strcasecmp(bn, bin_base)) { hit = 1; break; }
		}
		line = strtok(NULL, "\r\n");
	}
	free(txt);
	return hit;
}

static int find_cue_for_bin(const char *bin_name, char *cue_out, size_t cue_sz)
{
	int len = (int)strlen(bin_name);
	if (len <= 4 || strcasecmp(bin_name + len - 4, ".bin")) return 0;

	// Fast path: <stem>.cue next to <stem>.bin.
	if ((size_t)len < cue_sz)
	{
		memcpy(cue_out, bin_name, (size_t)(len - 4));
		memcpy(cue_out + len - 4, ".cue", 5);
		if (cue_references_bin(cue_out, cue_file_basename(bin_name))) return 1;
	}

	// Fallback: scan sibling .cue files in the same directory.
	char dir[1024] = {};
	const char *slash = strrchr(bin_name, '/');
	if (slash)
	{
		size_t dlen = (size_t)(slash - bin_name);
		if (dlen >= sizeof(dir)) return 0;
		memcpy(dir, bin_name, dlen);
		dir[dlen] = 0;
	}
	const char *bin_base = cue_file_basename(bin_name);
	DIR *d = opendir(getFullPath(dir));
	if (!d) return 0;

	int found = 0;
	struct dirent *de;
	while ((de = readdir(d)))
	{
		if (de->d_name[0] == '.') continue;
		size_t nlen = strlen(de->d_name);
		if (nlen <= 4 || strcasecmp(de->d_name + nlen - 4, ".cue")) continue;
		if (dir[0]) snprintf(cue_out, cue_sz, "%s/%s", dir, de->d_name);
		else        snprintf(cue_out, cue_sz, "%s", de->d_name);
		if (cue_references_bin(cue_out, bin_base)) { found = 1; break; }
	}
	closedir(d);
	return found;
}

int mac_cdrom_mount(int index, const char *name)
{
	if (index != mac_cdrom_slot()) return MAC_CDROM_PASSTHRU;
	mac_cdrom_unmount(index);

	int len = strlen(name);
	int r;
	char cue_path[1024];
	if (len > 4 && !strcasecmp(name + len - 4, ".chd"))      r = mount_chd(name);
	else if (len > 4 && !strcasecmp(name + len - 4, ".cue")) r = mount_cue(name);
	else if (find_cue_for_bin(name, cue_path, sizeof(cue_path)))
	{
		r = mount_cue(cue_path);
		if (r != MAC_CDROM_HANDLED)
		{
			mac_cdrom_unmount(index);
			r = mount_raw(name);
		}
	}
	else                                                     r = mount_raw(name);

	if (r == MAC_CDROM_HANDLED) cd.active = 1;
	else mac_cdrom_unmount(index);

	// Arm the boot repulse for HANDLED mounts; its own remount must not re-arm.
	if (!rp_firing)
	{
		if (r == MAC_CDROM_HANDLED && name && *name && is_mac_scsi_family() && !is_mac_scsi_optimized())
		{
			strncpy(rp_path, name, sizeof(rp_path) - 1);
			rp_path[sizeof(rp_path) - 1] = 0;
			rp_timer = GetTimer(60000);
			rp_armed = 1;
			rp_data_reads = 0;
		}
		else rp_armed = 0;
	}
	return r;
}

// One-shot boot repulse: re-fire the mount ~60 s after attach unless the guest
// read the disc — the Apple CD driver misses the single early attach pulse.
void mac_cdrom_poll(void)
{
	if (!rp_armed || !CheckTimer(rp_timer)) return;
	rp_armed = 0;
	if (!cd.active || !rp_path[0]) return;
	if (rp_data_reads > 8)
	{
		printf("Mac CD: boot repulse skipped (%u data reads — guest mounted it)\n", rp_data_reads);
		return;
	}
	printf("Mac CD: boot repulse — re-inserting %s (%u data reads)\n",
	       rp_path, rp_data_reads);
	rp_firing = 1;
	user_io_file_mount(rp_path, (unsigned char)mac_cdrom_slot(), 0, 0);
	rp_firing = 0;
}

static int audio_frame(uint32_t disc_lba)
{
	if (cd.aframe_lba == (int64_t)disc_lba) return 1;

	int ti = -1;
	for (int i = 0; i < cd.toc.last; i++)
	{
		if (cd.toc.tracks[i].type == TT_CDDA &&
		    (int)disc_lba >= cd.toc.tracks[i].start && (int)disc_lba < cd.toc.tracks[i].end)
			{ ti = i; break; }
	}
	if (ti < 0) return 0;
	cd_track_t *k = &cd.toc.tracks[ti];

	if (cd.is_chd)
	{
		if (mister_chd_read_sector(cd.toc.chd_f, (int)disc_lba + k->offset, 0, 0,
		                           2352, cd.aframe, cd.hunkbuf, &cd.hunknum) != CHDERR_NONE)
			return 0;
		// CHD stores CD-DA byteswapped; the window contract is bin byte order
		for (int i = 0; i < 2352; i += 2)
		{
			uint8_t x = cd.aframe[i];
			cd.aframe[i] = cd.aframe[i + 1];
			cd.aframe[i + 1] = x;
		}
	}
	else
	{
		diskled_on();
		if (!FileSeek(&k->f, (uint64_t)((int)disc_lba + k->offset) * k->sector_size, SEEK_SET))
			return 0;
		if (FileReadAdv(&k->f, cd.aframe, 2352) != 2352) return 0;
	}
	cd.aframe_lba = disc_lba;
	return 1;
}

void mac_cdrom_fill(int index, uint64_t lba, uint8_t *buf, int sz)
{
	memset(buf, 0, sz);
	if (index != mac_cdrom_slot() || !cd.active) return;

	// whole-frame CD-DA (user_io sets sz=2352): lba = MAC_CDROM_AUDIO_BLK + disc_lba
	if (sz == 2352)
	{
		if (lba >= MAC_CDROM_AUDIO_BLK && lba < MAC_CDROM_TOC_BLK &&
		    audio_frame((uint32_t)(lba - MAC_CDROM_AUDIO_BLK)))
			memcpy(buf, cd.aframe, 2352);
		return;
	}

	if (sz < 512 || (sz & 511) || sz > 4096) return;

	// TOC blob window
	if (lba >= MAC_CDROM_TOC_BLK && lba < MAC_CDROM_TOC_BLK + MAC_CDROM_TOC_BLKS)
	{
		if (sz != 512) return;
		memcpy(buf, cd.tocblob + (lba - MAC_CDROM_TOC_BLK) * 512, 512);
		return;
	}

	// raw audio window: 5 blocks per disc sector (2352 bytes + 208 pad)
	if (lba >= MAC_CDROM_AUDIO_BLK && lba < MAC_CDROM_WIN_BASE)
	{
		if (sz != 512) return;
		uint64_t rel  = lba - MAC_CDROM_AUDIO_BLK;
		uint32_t dlba = (uint32_t)(rel / 5);
		uint32_t part = (uint32_t)(rel % 5);
		if (!audio_frame(dlba)) return;          // silence
		uint32_t off = part * 512;
		if (off < 2352) memcpy(buf, cd.aframe + off, (2352 - off) < 512 ? (2352 - off) : 512);
		return;
	}

	// data window: de-headered 2048-byte sectors of the data track
	if (is_mac_scsi_optimized())
	{
		if (lba < MAC_CDROM_AUDIO_BLK && !mac_cd_read_keeps_audio()) mac_cd_play_stop(P());

		if (lba < MAC_CDROM_AUDIO_BLK && !cd.is_chd && !cd.multi_data && cd.trk >= 0 &&
		    cd.toc.tracks[cd.trk].sector_size == 2048 && cd.data_soff == 0)
		{
			cd_track_t *k = &cd.toc.tracks[cd.trk];
			uint64_t byte_pos = lba * 512ULL;
			uint64_t end      = cd.sectors * 2048ULL;
			if (byte_pos >= end) return;
			int n = (end - byte_pos < (uint64_t)sz) ? (int)(end - byte_pos) : sz;
			rp_data_reads += (uint32_t)(sz / 512);
			diskled_on();
			uint64_t src = (uint64_t)(k->start + k->offset) * 2048ULL + byte_pos;
			if (FileSeek(&k->f, src, SEEK_SET)) FileReadAdv(&k->f, buf, n);
			return;
		}
	}
	for (int pos = 0; pos < sz; )
	{
		uint64_t byte_pos = lba * 512ULL;
		uint64_t cd_lba   = byte_pos >> 11;
		uint32_t off      = (uint32_t)(byte_pos & 2047ULL);
		int      rem      = sz - pos;
		int      chunk    = (int)(2048U - off);
		if (chunk > rem) chunk = rem;
		uint32_t blks     = (uint32_t)(chunk >> 9);

		// data-window reads = the guest genuinely reading (boot-repulse skip signal)
		if (lba < MAC_CDROM_AUDIO_BLK)
		{
			uint64_t max_b = MAC_CDROM_AUDIO_BLK - lba;
			rp_data_reads += (max_b < blks) ? (uint32_t)max_b : blks;
			if (max_b < blks) break;
		}
		else break;

		if (cd_lba >= cd.sectors) break;      // past leadout: zeros

		// Audio-only disc: no data track exists, so there is nothing to serve
		if (cd.trk < 0) break;

		int trk_idx   = -1;
		cd_track_t *k = NULL;
		uint32_t soff = cd.data_soff;
		int frame_lba = 0;
		if (!cd.multi_data)
		{
			trk_idx   = cd.trk;
			k         = &cd.toc.tracks[trk_idx];
			frame_lba = (int)cd_lba + k->start + k->offset;
		}
		else
		{
			for (int i = 0; i < cd.toc.last; i++)
			{
				if (cd.toc.tracks[i].type != TT_CDDA &&
				    (int)cd_lba >= cd.toc.tracks[i].start &&
				    (int)cd_lba <  cd.toc.tracks[i].end)
				{
					trk_idx   = i;
					k         = &cd.toc.tracks[i];
					soff      = layout_data_off(k->type == TT_MODE2, k->sector_size);
					frame_lba = (int)cd_lba + k->offset;
					break;
				}
			}
		}

		if (k && frame_lba >= 0)
		{
			if (cd.is_chd)
			{
				if (mister_chd_read_sector(cd.toc.chd_f, frame_lba, 0, soff + off,
				                           (uint32_t)chunk, buf + pos, cd.hunkbuf, &cd.hunknum) != CHDERR_NONE)
					memset(buf + pos, 0, (size_t)chunk);
			}
			else if (k->sector_size > 0 && (uint32_t)k->sector_size <= 2352U)
			{
				uint32_t ss = (uint32_t)k->sector_size;
				if (cd.rcache_trk != trk_idx || frame_lba < cd.rcache_base ||
				    frame_lba >= cd.rcache_base + (int)cd.rcache_cnt)
				{
					cd.rcache_trk = -1;
					cd.rcache_cnt = 0;
					uint32_t max_fr = (uint32_t)(k->f.size / ss);
					if ((uint32_t)frame_lba < max_fr)
					{
						uint32_t want = max_fr - (uint32_t)frame_lba;
						if (want > RAW_CACHE_FRAMES) want = RAW_CACHE_FRAMES;
						diskled_on();
						if (FileSeek(&k->f, (uint64_t)(uint32_t)frame_lba * ss, SEEK_SET))
						{
							int got = FileReadAdv(&k->f, cd.rcache, (int)(want * ss));
							if (got >= (int)ss)
							{
								cd.rcache_trk  = trk_idx;
								cd.rcache_base = frame_lba;
								cd.rcache_cnt  = (uint32_t)got / ss;
							}
						}
					}
				}
				if (cd.rcache_trk == trk_idx && frame_lba >= cd.rcache_base &&
				    frame_lba < cd.rcache_base + (int)cd.rcache_cnt)
				{
					uint8_t *raw = cd.rcache + (uint32_t)(frame_lba - cd.rcache_base) * ss;
					uint32_t eff_soff = soff;
					if (ss == 2352 && eff_soff == 24 && !memcmp(raw, cd_raw_sync, sizeof(cd_raw_sync)) && raw[15] == 1)
						eff_soff = 16;
					memcpy(buf + pos, raw + eff_soff + off, (size_t)chunk);
				}
			}
		}

		pos += chunk;
		lba += blks;
	}
}

void mac_cdrom_window_fill(uint32_t lba, uint8_t *buf, int sz)
{
	memset(buf, 0, sz);
	mac_cd_play *p = P();

	if (lba >= MAC_CDROM_RESP_BLK && lba < MAC_CDROM_RESP_BLK + 0x01000000u)
	{
		if (sz < 512) return;
		uint8_t op = (uint8_t)(lba >> 16), a = (uint8_t)(lba >> 8), b = (uint8_t)lba;
		const mac_cd_toc *t = cd.active ? &cd.mtoc : NULL;
		mac_cd_pos pos;
		switch (op)
		{
		case 0x12: mac_cd_resp_inquiry(buf); break;
		case 0x1A: mac_cd_resp_mode_sense(a & 0x3F, last_sectors - 1, p->ports, buf); break;
		case 0x43: if (t) mac_cd_resp_toc_43(t, a, b, buf); break;
		case 0xC1: if (t) mac_cd_resp_toc_c1(t, a, b, buf); break;
		case 0x42: mac_cd_play_pos(p, &pos); mac_cd_resp_subch(&pos, a, b, buf); break;
		case 0xC2: mac_cd_play_pos(p, &pos); mac_cd_resp_subq(&pos, buf); break;
		case 0xCC: mac_cd_play_pos(p, &pos); mac_cd_resp_astat(&pos, a, buf); break;
		default: break;
		}
		return;
	}

	if (lba == MAC_CDROM_FRAME_BLK)
	{
		if (sz < 2358) return;
		uint32_t flba = 0;
		int have = mac_cd_play_frame(p, &flba);
		if (have && cd.active && audio_frame(flba))
		{
			memcpy(buf, cd.aframe, 2352);
			mac_cd_play_scale(p, (int16_t *)buf, 588);
		}
		buf[2352] = mac_cd_play_ast(p);
		buf[2353] = (uint8_t)have;
		buf[2354] = (uint8_t)p->flush_gen;         buf[2355] = (uint8_t)(p->flush_gen >> 8);
		buf[2356] = (uint8_t)(p->flush_gen >> 16); buf[2357] = (uint8_t)(p->flush_gen >> 24);
	}
}

void mac_cdrom_command(uint32_t lba, const uint8_t *buf, int sz)
{
	if (sz < 512) return;
	mac_cd_play *p = P();
	uint8_t op = (uint8_t)(lba >> 16);
	const uint8_t *cdb = buf + MAC_CDROM_CMD_CDB;
	switch (op)
	{
	case 0xFF: mac_cd_play_init(p); break;
	case 0xFE: mac_cd_play_stop(p); break;
	case 0x1B: case 0xC0: mac_cd_play_stop(p); break;
	case 0x15: mac_cd_play_command(p, cdb, buf, cdb[4]); break;
	case 0x1E: case 0xBB: case 0xCE: break;
	default:
		mac_cd_play_command(p, cdb, NULL, 0);
		printf("Mac CD: cmd %02X %02X %02X%02X%02X%02X %02X%02X%02X%02X -> st %d cur %u stop %u\n",
		       cdb[0], cdb[1], cdb[2], cdb[3], cdb[4], cdb[5], cdb[6], cdb[7], cdb[8], cdb[9],
		       p->state, p->cur, p->stop);
		break;
	}
}
