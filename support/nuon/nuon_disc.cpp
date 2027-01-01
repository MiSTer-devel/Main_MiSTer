#include <algorithm>
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <libchdr/chd.h>
#include <libchdr/cdrom.h>

#include "../../file_io.h"
#include "../../user_io.h"
#include "nuon.h"
#include "nuon_frames.h"
#include "nuon_vdisc.h"

namespace {

static const uint64_t DVD_SIZE_THRESH  = 800ULL * 1024ULL * 1024ULL;
static const uint32_t DVD_CHD_META_TAG = CHD_MAKE_TAG('D', 'V', 'D', ' ');

enum ProviderKind
{
	PROV_NONE = 0,
	PROV_ISO,
	PROV_CHD_2048,
	PROV_CHD_CD,
	PROV_CUE,
	PROV_VDISC
};

enum TrackType
{
	TRK_AUDIO = 0,
	TRK_MODE1 = 1,
	TRK_MODE2 = 2
};

struct NuonTrack
{
	int      track_num;
	int      type;          // TRK_AUDIO / TRK_MODE1 / TRK_MODE2
	int      file_idx;      // index into cue_files (-1 for CHD)
	uint32_t src_ss;        // source bytes/sector (2048, 2336, 2352, 2324)
	uint32_t idx0;          // absolute frame of INDEX 00 (>= 150)
	uint32_t start;         // absolute frame of INDEX 01 (>= 150)
	uint32_t end;           // exclusive end absolute frame
	uint32_t stored_start;  // first absolute frame backed by file/CHD data
	uint32_t stored_end;    // exclusive end absolute frame backed by data
	uint32_t src_base;      // CHD unit index or file sector base
};

struct CueFile
{
	fileTYPE f;
	uint64_t data_off;
	uint64_t data_len;
	uint32_t base_frame;
	int      swap_audio;
};

static ProviderKind     g_prov = PROV_NONE;
static nuon_disc_info_t g_info = {};
static NuonTrack        g_tracks[100];
static int              g_ntracks = 0;
static uint32_t         g_leadout_frame = 150;

static fileTYPE         g_iso_file;

static chd_file        *g_chd = nullptr;
static uint32_t         g_chd_hunkbytes = 0;
static uint32_t         g_chd_unitbytes = 0;
static uint8_t         *g_chd_hunk[2] = { nullptr, nullptr };
static int              g_chd_hunknum[2] = { -1, -1 };
static int              g_chd_mru = 0;

static CueFile          g_cue_files[100];
static int              g_ncue_files = 0;

static uint8_t          g_sec_cache[NUON_CD_FRAME];
static uint32_t         g_sec_cache_idx = 0xFFFFFFFFU;

static inline uint8_t to_bcd(uint32_t v)
{
	v %= 100U;
	return (uint8_t)(((v / 10U) << 4) | (v % 10U));
}

static inline uint16_t rd_le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd_le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static void swap_audio_16(uint8_t *buf)
{
	for (uint32_t i = 0; i < 2352; i += 2)
	{
		uint8_t t = buf[i];
		buf[i] = buf[i + 1];
		buf[i + 1] = t;
	}
}

static const uint8_t *chd_get_hunk_ptr(uint32_t hunk_idx)
{
	for (int s = 0; s < 2; s++)
	{
		if (g_chd_hunknum[s] == (int)hunk_idx)
		{
			g_chd_mru = s;
			return g_chd_hunk[s];
		}
	}
	int victim = g_chd_mru ^ 1;
	if (!g_chd_hunk[victim]) return nullptr;
	if (chd_read(g_chd, hunk_idx, g_chd_hunk[victim]) != CHDERR_NONE) return nullptr;
	g_chd_hunknum[victim] = (int)hunk_idx;
	g_chd_mru = victim;
	return g_chd_hunk[victim];
}

static bool read_2048_raw_provider(uint32_t lba, uint8_t out[2048])
{
	memset(out, 0, 2048);
	if (g_prov == PROV_ISO)
	{
		uint64_t off = (uint64_t)lba * 2048ULL;
		if (off + 2048ULL > (uint64_t)g_iso_file.size) return false;
		return FileSeek(&g_iso_file, (__off64_t)off, SEEK_SET) && FileReadAdv(&g_iso_file, out, 2048) == 2048;
	}
	if (g_prov == PROV_CHD_2048)
	{
		uint32_t per_hunk = g_chd_hunkbytes / 2048U;
		if (!per_hunk) return false;
		uint32_t h = lba / per_hunk;
		uint32_t u = lba % per_hunk;
		const uint8_t *hp = chd_get_hunk_ptr(h);
		if (!hp) return false;
		memcpy(out, hp + u * 2048U, 2048);
		return true;
	}
	return false;
}

static bool probe_udf_or_dvd(uint32_t total_sectors)
{
	if ((uint64_t)total_sectors * 2048ULL > DVD_SIZE_THRESH) return true;

	uint8_t sec[2048];
	for (uint32_t lba = 16; lba <= 24 && lba < total_sectors; lba++)
	{
		if (!read_2048_raw_provider(lba, sec)) continue;
		if (!memcmp(sec + 1, "BEA01", 5) || !memcmp(sec + 1, "NSR02", 5) || !memcmp(sec + 1, "NSR03", 5))
			return true;
	}

	if (total_sectors > 256 && read_2048_raw_provider(256, sec))
	{
		uint16_t tag_id = rd_le16(sec + 0);
		uint16_t tag_ver = rd_le16(sec + 2);
		uint8_t tag_csum = sec[4];
		uint32_t tag_loc = rd_le32(sec + 12);
		uint8_t calc = 0;
		for (int i = 0; i < 16; i++) if (i != 4) calc = (uint8_t)(calc + sec[i]);
		if (tag_id == 2 && (tag_ver == 2 || tag_ver == 3) && tag_csum == calc && tag_loc == 256)
			return true;
	}

	return false;
}

static void set_single_data_cd_toc(uint32_t sectors, bool raw_2352)
{
	g_ntracks = 1;
	NuonTrack &tr = g_tracks[0];
	memset(&tr, 0, sizeof(tr));
	tr.track_num = 1;
	tr.type = TRK_MODE1;
	tr.file_idx = 0;
	tr.src_ss = raw_2352 ? 2352 : 2048;
	tr.idx0 = 150;
	tr.start = 150;
	tr.end = 150 + sectors;
	tr.stored_start = 150;
	tr.stored_end = 150 + sectors;
	tr.src_base = 0;
	g_leadout_frame = 150 + sectors;

	g_info.disc_type = NUON_DISC_CD;
	g_info.raw_2352 = raw_2352 ? 1 : 0;
	g_info.has_cdda = 0;
	g_info.default_cdda = 0;
	g_info.track_count = 1;
	g_info.sector_size = raw_2352 ? 2352 : 2048;
	g_info.total_sectors = sectors;
	g_info.virtual_byte_size = (uint64_t)sectors * g_info.sector_size;
}

static void set_dvd_info(uint32_t sectors)
{
	g_ntracks = 0;
	g_leadout_frame = 150;
	g_info.disc_type = NUON_DISC_DVD;
	g_info.raw_2352 = 0;
	g_info.has_cdda = 0;
	g_info.default_cdda = 0;
	g_info.track_count = 0;
	g_info.sector_size = 2048;
	g_info.total_sectors = sectors;
	g_info.virtual_byte_size = (uint64_t)sectors * 2048ULL;
}

static int mount_iso_or_bin(const char *filename)
{
	if (!FileOpen(&g_iso_file, filename)) return 0;
	uint64_t sz = (uint64_t)g_iso_file.size;
	if (sz == 0) return 0;

	uint8_t h0[16] = {};
	FileSeek(&g_iso_file, 0, SEEK_SET);
	FileReadAdv(&g_iso_file, h0, 16);

	// Some tools leave a few bytes after the last sector of an ISO
	uint8_t vd[6] = {};
	FileSeek(&g_iso_file, 16 * 2048, SEEK_SET);
	FileReadAdv(&g_iso_file, vd, 6);
	bool is_iso = !memcmp(vd + 1, "CD001", 5) || !memcmp(vd + 1, "BEA01", 5);

	static const uint8_t cd_sync[12] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
	bool raw_bin = false;
	if ((sz % 2352ULL == 0) && !memcmp(h0, cd_sync, 12) && (h0[15] == 1 || h0[15] == 2))
		raw_bin = true;
	else if (!is_iso && (sz % 2048ULL != 0) && (sz % 2352ULL == 0))
		raw_bin = true;
	else if (!is_iso && (sz % 2048ULL != 0))
		return 0;

	g_prov = PROV_ISO;
	if (raw_bin)
	{
		uint32_t sects = (uint32_t)(sz / 2352ULL);
		if (!sects) return 0;
		set_single_data_cd_toc(sects, true);
		return 1;
	}

	uint32_t sects = (uint32_t)(sz / 2048ULL);
	if (!sects) return 0;
	if (probe_udf_or_dvd(sects))
		set_dvd_info(sects);
	else
		set_single_data_cd_toc(sects, false);
	return 1;
}

static int mount_chd(const char *filename)
{
	if (chd_open(getFullPath(filename), CHD_OPEN_READ, NULL, &g_chd) != CHDERR_NONE || !g_chd)
	{
		g_chd = nullptr;
		return 0;
	}

	const chd_header *hdr = chd_get_header(g_chd);
	if (!hdr || hdr->hunkbytes == 0) return 0;

#ifdef FD_CLOEXEC
	core_file *cf = chd_core_file(g_chd);
	if (cf && cf->argp)
	{
		int fd = fileno((FILE *)cf->argp);
		if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
	}
#endif

	g_chd_hunkbytes = hdr->hunkbytes;
	g_chd_unitbytes = hdr->unitbytes;
	for (int s = 0; s < 2; s++)
	{
		g_chd_hunk[s] = (uint8_t *)malloc(g_chd_hunkbytes);
		g_chd_hunknum[s] = -1;
		if (!g_chd_hunk[s]) return 0;
	}

	char meta_probe[512] = {};
	bool has_cd_meta =
		(chd_get_metadata(g_chd, CDROM_TRACK_METADATA2_TAG, 0, meta_probe, sizeof(meta_probe) - 1, NULL, NULL, NULL) == CHDERR_NONE) ||
		(chd_get_metadata(g_chd, CDROM_TRACK_METADATA_TAG, 0, meta_probe, sizeof(meta_probe) - 1, NULL, NULL, NULL) == CHDERR_NONE);

	if (!has_cd_meta)
	{
		uint32_t ub = g_chd_unitbytes ? g_chd_unitbytes : 2048U;
		if (ub != 2048U || (g_chd_hunkbytes % 2048U) != 0) return 0;
		g_chd_unitbytes = 2048U;
		uint64_t logical = hdr->logicalbytes ? hdr->logicalbytes : ((uint64_t)hdr->totalhunks * g_chd_hunkbytes);
		uint32_t sects = (uint32_t)(logical / 2048ULL);
		if (!sects) return 0;

		g_prov = PROV_CHD_2048;
		uint8_t dvd_tag_buf[16];
		bool has_dvd_tag = (chd_get_metadata(g_chd, DVD_CHD_META_TAG, 0, dvd_tag_buf, sizeof(dvd_tag_buf), NULL, NULL, NULL) == CHDERR_NONE);
		if (has_dvd_tag || probe_udf_or_dvd(sects))
			set_dvd_info(sects);
		else
			set_single_data_cd_toc(sects, false);
		return 1;
	}

	// CD CHD (CHT2 / CHTR, 2448 B units)
	uint32_t ub = g_chd_unitbytes ? g_chd_unitbytes : CD_FRAME_SIZE;
	if (ub < 2352U || (g_chd_hunkbytes % ub) != 0) return 0;
	g_chd_unitbytes = ub;

	uint32_t chd_unit_cursor = 0;
	uint32_t disc_frame_cursor = 150;
	int any_cdda = 0;

	for (int t = 0; t < 99; t++)
	{
		char tmp[512] = {};
		int track_id = 0, frames = 0, pregap = 0, postgap = 0;
		char ttype[64] = {}, stype[32] = {}, pgtype[32] = {}, pgsub[32] = {};

		if (chd_get_metadata(g_chd, CDROM_TRACK_METADATA2_TAG, t, tmp, sizeof(tmp) - 1, NULL, NULL, NULL) == CHDERR_NONE)
		{
			if (sscanf(tmp, CDROM_TRACK_METADATA2_FORMAT, &track_id, ttype, stype, &frames, &pregap, pgtype, pgsub, &postgap) != 8) break;
		}
		else if (chd_get_metadata(g_chd, CDROM_TRACK_METADATA_TAG, t, tmp, sizeof(tmp) - 1, NULL, NULL, NULL) == CHDERR_NONE)
		{
			if (sscanf(tmp, CDROM_TRACK_METADATA_FORMAT, &track_id, ttype, stype, &frames) != 4) break;
		}
		else
		{
			break;
		}
		if (frames <= 0) break;
		if (pregap < 0) pregap = 0;
		if (postgap < 0) postgap = 0;

		NuonTrack &tr = g_tracks[g_ntracks];
		memset(&tr, 0, sizeof(tr));
		tr.track_num = (track_id >= 1 && track_id <= 99) ? track_id : (g_ntracks + 1);
		tr.file_idx = -1;

		if (!strcmp(ttype, "MODE1_RAW"))            { tr.type = TRK_MODE1; tr.src_ss = 2352; }
		else if (!strcmp(ttype, "MODE2_RAW"))       { tr.type = TRK_MODE2; tr.src_ss = 2352; }
		else if (!strcmp(ttype, "MODE1"))           { tr.type = TRK_MODE1; tr.src_ss = 2048; }
		else if (!strcmp(ttype, "MODE2_FORM1"))     { tr.type = TRK_MODE2; tr.src_ss = 2048; }
		else if (!strcmp(ttype, "MODE2") || !strcmp(ttype, "MODE2_FORM_MIX")) { tr.type = TRK_MODE2; tr.src_ss = 2336; }
		else if (!strcmp(ttype, "MODE2_FORM2"))     { tr.type = TRK_MODE2; tr.src_ss = 2324; }
		else if (!strcmp(ttype, "AUDIO"))           { tr.type = TRK_AUDIO; tr.src_ss = 2352; any_cdda = 1; }
		else return 0;

		bool pg_stored = (pgtype[0] == 'V');
		tr.idx0 = disc_frame_cursor;
		tr.start = disc_frame_cursor + (uint32_t)pregap;
		tr.stored_start = pg_stored ? tr.idx0 : tr.start;
		tr.stored_end = tr.stored_start + (uint32_t)frames;
		tr.end = tr.stored_end + (uint32_t)postgap;
		tr.src_base = chd_unit_cursor;

		disc_frame_cursor = tr.end;
		chd_unit_cursor += (uint32_t)(((frames + CD_TRACK_PADDING - 1) / CD_TRACK_PADDING) * CD_TRACK_PADDING);
		g_ntracks++;
	}

	if (!g_ntracks || disc_frame_cursor <= 150) return 0;

	g_prov = PROV_CHD_CD;
	g_leadout_frame = disc_frame_cursor;
	g_info.disc_type = NUON_DISC_CD;
	g_info.raw_2352 = 1;
	g_info.has_cdda = any_cdda;
	g_info.default_cdda = (g_tracks[0].type == TRK_AUDIO) ? 1 : 0;
	g_info.track_count = g_ntracks;
	g_info.sector_size = 2352;
	g_info.total_sectors = g_leadout_frame - 150U;
	g_info.virtual_byte_size = (uint64_t)g_info.total_sectors * 2352ULL;
	return 1;
}

static int parse_msf(const char *s)
{
	int m = 0, sec = 0, f = 0;
	if (sscanf(s, "%d:%d:%d", &m, &sec, &f) != 3 || m < 0 || sec < 0 || sec >= 60 || f < 0 || f >= 75)
		return -1;
	return (m * 60 + sec) * 75 + f;
}

static bool parse_wav_chunk(CueFile *cf)
{
	uint8_t h[24];
	bool fmt_ok = false;
	if (!FileSeek(&cf->f, 0, SEEK_SET) || FileReadAdv(&cf->f, h, 12) != 12) return false;
	if (memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return false;

	for (uint64_t pos = 12; pos + 8 <= (uint64_t)cf->f.size;)
	{
		if (!FileSeek(&cf->f, (__off64_t)pos, SEEK_SET) || FileReadAdv(&cf->f, h, 8) != 8) return false;
		uint32_t len = rd_le32(h + 4);
		if (!memcmp(h, "fmt ", 4))
		{
			if (len < 16 || FileReadAdv(&cf->f, h + 8, 16) != 16) return false;
			uint16_t fmt = rd_le16(h + 8);
			uint16_t ch = rd_le16(h + 10);
			uint32_t rate = rd_le32(h + 12);
			uint16_t bits = rd_le16(h + 22);
			fmt_ok = (fmt == 1 || fmt == 0xFFFE) && ch == 2 && rate == 44100 && bits == 16;
		}
		else if (!memcmp(h, "data", 4))
		{
			if (!fmt_ok) return false;
			cf->data_off = pos + 8;
			uint64_t avail = (uint64_t)cf->f.size - cf->data_off;
			cf->data_len = std::min<uint64_t>(len, avail);
			return true;
		}
		pos += 8ULL + len + (len & 1U);
	}
	return false;
}

static bool open_cue_track_file(CueFile *cf, const char *cue_dir, const char *raw_ref)
{
	char cand[1024];
	if (cue_dir[0]) snprintf(cand, sizeof(cand), "%s/%s", cue_dir, raw_ref);
	else snprintf(cand, sizeof(cand), "%s", raw_ref);
	if (FileOpen(&cf->f, cand, 1)) return true;

	const char *base = strrchr(raw_ref, '/');
	const char *bslash = strrchr(raw_ref, '\\');
	if (bslash && (!base || bslash > base)) base = bslash;
	base = base ? (base + 1) : raw_ref;

	if (cue_dir[0]) snprintf(cand, sizeof(cand), "%s/%s", cue_dir, base);
	else snprintf(cand, sizeof(cand), "%s", base);
	if (FileOpen(&cf->f, cand, 1)) return true;

	// Case-insensitive directory lookup fallback on Linux/ext/exFAT
	const char *dir_full = getFullPath(cue_dir[0] ? cue_dir : ".");
	DIR *d = opendir(dir_full);
	if (!d) return false;
	bool opened = false;
	while (struct dirent *de = readdir(d))
	{
		if (!strcasecmp(de->d_name, base))
		{
			if (cue_dir[0]) snprintf(cand, sizeof(cand), "%s/%s", cue_dir, de->d_name);
			else snprintf(cand, sizeof(cand), "%s", de->d_name);
			opened = (FileOpen(&cf->f, cand, 1) != 0);
			break;
		}
	}
	closedir(d);
	return opened;
}

static void close_cue_track(int t)
{
	if (t < 0) return;
	NuonTrack &tr = g_tracks[t];
	if (!tr.end)
	{
		const CueFile &cf = g_cue_files[tr.file_idx];
		uint32_t f_sects = tr.src_ss ? (uint32_t)(cf.data_len / tr.src_ss) : 0;
		tr.stored_end = tr.src_base + f_sects;
		tr.end = tr.stored_end;
	}
}

static int mount_cue(const char *filename)
{
	static char text[64 * 1024];
	memset(text, 0, sizeof(text));
	if (!FileLoad(filename, text, sizeof(text) - 1)) return 0;

	char cue_dir[1024];
	snprintf(cue_dir, sizeof(cue_dir), "%s", filename);
	char *slash = strrchr(cue_dir, '/');
	if (slash) *slash = 0;
	else cue_dir[0] = 0;

	uint32_t pos_frame = 150;
	int cur_t = -1;
	uint32_t cur_gap = 0;
	int any_cdda = 0;

	char *line = text;
	// Skip UTF-8 BOM if present
	if ((uint8_t)line[0] == 0xEF && (uint8_t)line[1] == 0xBB && (uint8_t)line[2] == 0xBF) line += 3;

	while (line && *line)
	{
		char *next = strchr(line, '\n');
		if (next) *next++ = 0;
		while (*line == ' ' || *line == '\t') line++;
		char *end = line + strlen(line);
		while (end > line && (end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t')) *--end = 0;

		if (!strncasecmp(line, "FILE ", 5))
		{
			if (cur_t >= 0)
			{
				close_cue_track(cur_t);
				pos_frame = g_tracks[cur_t].end;
			}
			const char *p = line + 5;
			while (*p == ' ' || *p == '\t') p++;
			char ref[1024];
			size_t ri = 0;
			if (*p == '"')
			{
				p++;
				while (*p && *p != '"' && ri + 1 < sizeof(ref)) ref[ri++] = *p++;
				if (*p == '"') p++;
			}
			else
			{
				while (*p && *p != ' ' && *p != '\t' && ri + 1 < sizeof(ref)) ref[ri++] = *p++;
			}
			ref[ri] = 0;
			while (*p == ' ' || *p == '\t') p++;

			if (g_ncue_files >= 100 || !ref[0]) return 0;
			CueFile *cf = &g_cue_files[g_ncue_files];
			if (!open_cue_track_file(cf, cue_dir, ref)) return 0;
			cf->base_frame = pos_frame;
			cf->data_off = 0;
			cf->data_len = (uint64_t)cf->f.size;
			cf->swap_audio = (!strncasecmp(p, "MOTOROLA", 8)) ? 1 : 0;

			if (!strncasecmp(p, "MP3", 3) || !strncasecmp(p, "FLAC", 4) || !strncasecmp(p, "OGG", 3) || !strncasecmp(p, "AIFF", 4))
				return 0;
			if (!strncasecmp(p, "WAVE", 4) && !parse_wav_chunk(cf))
				return 0;

			g_ncue_files++;
		}
		else if (!strncasecmp(line, "TRACK ", 6))
		{
			if (!g_ncue_files || g_ntracks >= 99) return 0;
			int tnum = atoi(line + 6);
			cur_t = g_ntracks++;
			cur_gap = 0;
			NuonTrack &tr = g_tracks[cur_t];
			memset(&tr, 0, sizeof(tr));
			tr.track_num = (tnum >= 1 && tnum <= 99) ? tnum : (cur_t + 1);
			tr.file_idx = g_ncue_files - 1;
			tr.src_base = g_cue_files[tr.file_idx].base_frame;

			if (strcasestr(line, "MODE1/2352"))      { tr.type = TRK_MODE1; tr.src_ss = 2352; }
			else if (strcasestr(line, "MODE1/2048")) { tr.type = TRK_MODE1; tr.src_ss = 2048; }
			else if (strcasestr(line, "MODE2/2352")) { tr.type = TRK_MODE2; tr.src_ss = 2352; }
			else if (strcasestr(line, "MODE2/2336")) { tr.type = TRK_MODE2; tr.src_ss = 2336; }
			else if (strcasestr(line, "AUDIO"))      { tr.type = TRK_AUDIO; tr.src_ss = 2352; any_cdda = 1; }
			else return 0;
		}
		else if (cur_t >= 0 && !strncasecmp(line, "PREGAP ", 7))
		{
			int g = parse_msf(line + 7);
			if (g > 0)
			{
				cur_gap = (uint32_t)g;
				g_tracks[cur_t].src_base += cur_gap;
				g_cue_files[g_tracks[cur_t].file_idx].base_frame += cur_gap;
			}
		}
		else if (cur_t >= 0 && !strncasecmp(line, "INDEX ", 6))
		{
			int idx = atoi(line + 6);
			const char *p = line + 6;
			while (*p && *p != ' ' && *p != '\t') p++;
			while (*p == ' ' || *p == '\t') p++;
			int f = parse_msf(p);
			if (f < 0) { line = next; continue; }

			NuonTrack &tr = g_tracks[cur_t];
			uint32_t abs_f = tr.src_base + (uint32_t)f;
			if (idx == 0)
			{
				tr.idx0 = abs_f;
			}
			else if (idx == 1)
			{
				tr.start = abs_f;
				if (!tr.idx0) tr.idx0 = abs_f - cur_gap;
				tr.stored_start = tr.idx0 + cur_gap;
				if (cur_t > 0 && g_tracks[cur_t - 1].file_idx == tr.file_idx && !g_tracks[cur_t - 1].end)
				{
					g_tracks[cur_t - 1].end = tr.idx0;
					g_tracks[cur_t - 1].stored_end = tr.idx0;
				}
			}
		}
		else if (cur_t >= 0 && !strncasecmp(line, "POSTGAP ", 8))
		{
			int g = parse_msf(line + 8);
			if (g > 0)
			{
				close_cue_track(cur_t);
				g_tracks[cur_t].end += (uint32_t)g;
			}
		}

		line = next;
	}

	if (cur_t < 0) return 0;
	close_cue_track(cur_t);
	for (int i = 0; i < g_ntracks; i++)
	{
		if (!g_tracks[i].start) g_tracks[i].start = g_tracks[i].src_base;
		if (!g_tracks[i].idx0) g_tracks[i].idx0 = g_tracks[i].start;
		if (!g_tracks[i].stored_start) g_tracks[i].stored_start = g_tracks[i].idx0;
		if (!g_tracks[i].stored_end) g_tracks[i].stored_end = g_tracks[i].end;
	}

	g_leadout_frame = g_tracks[g_ntracks - 1].end;
	if (g_leadout_frame <= 150) return 0;

	g_prov = PROV_CUE;
	bool pure_cooked = (g_ntracks == 1 && g_tracks[0].type == TRK_MODE1 && g_tracks[0].src_ss == 2048 &&
	                    g_tracks[0].start == 150 && g_tracks[0].stored_start == 150);

	g_info.disc_type = NUON_DISC_CD;
	g_info.raw_2352 = pure_cooked ? 0 : 1;
	g_info.has_cdda = any_cdda;
	g_info.default_cdda = (g_tracks[0].type == TRK_AUDIO) ? 1 : 0;
	g_info.track_count = g_ntracks;
	g_info.sector_size = pure_cooked ? 2048 : 2352;
	g_info.total_sectors = g_leadout_frame - 150U;
	g_info.virtual_byte_size = (uint64_t)g_info.total_sectors * g_info.sector_size;
	return 1;
}

static void read_one_disc_sector(uint32_t sec_idx, uint8_t *out)
{
	uint32_t ss = g_info.sector_size;
	memset(out, 0, ss);
	if (sec_idx >= g_info.total_sectors) return;

	switch (g_prov)
	{
	case PROV_ISO:
		{
			uint64_t off = (uint64_t)sec_idx * ss;
			if (off + ss <= (uint64_t)g_iso_file.size && FileSeek(&g_iso_file, (__off64_t)off, SEEK_SET))
				FileReadAdv(&g_iso_file, out, (int)ss);
		}
		break;

	case PROV_CHD_2048:
		read_2048_raw_provider(sec_idx, out);
		break;

	case PROV_VDISC:
		nuon_vdisc_read_sector(sec_idx, out);
		break;

	case PROV_CHD_CD:
		{
			uint32_t abs_f = 150U + sec_idx;
			const NuonTrack *tr = nullptr;
			for (int i = 0; i < g_ntracks; i++)
			{
				if (abs_f >= g_tracks[i].idx0 && abs_f < g_tracks[i].end) { tr = &g_tracks[i]; break; }
			}
			if (!tr || abs_f < tr->stored_start || abs_f >= tr->stored_end) return;

			uint32_t chd_unit = tr->src_base + (abs_f - tr->stored_start);
			uint32_t per_hunk = g_chd_hunkbytes / g_chd_unitbytes;
			if (!per_hunk) return;
			const uint8_t *hp = chd_get_hunk_ptr(chd_unit / per_hunk);
			if (!hp) return;
			const uint8_t *up = hp + (chd_unit % per_hunk) * g_chd_unitbytes;

			if (tr->src_ss == 2352)
			{
				memcpy(out, up, 2352);
				if (tr->type == TRK_AUDIO) swap_audio_16(out);
			}
			else
			{
				nuon_cd_frame(out, abs_f, tr->type == TRK_MODE2, up, tr->src_ss);
			}
		}
		break;

	case PROV_CUE:
		{
			if (!g_info.raw_2352)
			{
				CueFile &cf = g_cue_files[g_tracks[0].file_idx];
				uint64_t off = cf.data_off + (uint64_t)sec_idx * 2048ULL;
				if (off + 2048ULL <= cf.data_off + cf.data_len && FileSeek(&cf.f, (__off64_t)off, SEEK_SET))
					FileReadAdv(&cf.f, out, 2048);
				return;
			}

			uint32_t abs_f = 150U + sec_idx;
			const NuonTrack *tr = nullptr;
			for (int i = 0; i < g_ntracks; i++)
			{
				if (abs_f >= g_tracks[i].idx0 && abs_f < g_tracks[i].end) { tr = &g_tracks[i]; break; }
			}
			if (!tr || abs_f < tr->stored_start || abs_f >= tr->stored_end) return;

			CueFile &cf = g_cue_files[tr->file_idx];
			uint32_t f_sec = abs_f - tr->src_base;
			uint64_t off = cf.data_off + (uint64_t)f_sec * tr->src_ss;
			if (off + tr->src_ss > cf.data_off + cf.data_len) return;

			if (tr->src_ss == 2352)
			{
				if (FileSeek(&cf.f, (__off64_t)off, SEEK_SET) && FileReadAdv(&cf.f, out, 2352) == 2352)
				{
					if (tr->type == TRK_AUDIO && cf.swap_audio) swap_audio_16(out);
				}
			}
			else
			{
				uint8_t tmp[2336] = {};
				if (FileSeek(&cf.f, (__off64_t)off, SEEK_SET) && FileReadAdv(&cf.f, tmp, (int)tr->src_ss) == (int)tr->src_ss)
					nuon_cd_frame(out, abs_f, tr->type == TRK_MODE2, tmp, tr->src_ss);
			}
		}
		break;

	default:
		break;
	}
}

} // namespace

void nuon_disc_unmount()
{
	if (g_iso_file.opened()) FileClose(&g_iso_file);
	for (int i = 0; i < g_ncue_files; i++)
	{
		if (g_cue_files[i].f.opened()) FileClose(&g_cue_files[i].f);
	}
	g_ncue_files = 0;

	if (g_chd) { chd_close(g_chd); g_chd = nullptr; }
	for (int s = 0; s < 2; s++)
	{
		if (g_chd_hunk[s]) { free(g_chd_hunk[s]); g_chd_hunk[s] = nullptr; }
		g_chd_hunknum[s] = -1;
	}
	g_chd_hunkbytes = 0;
	g_chd_unitbytes = 0;
	g_chd_mru = 0;

	nuon_vdisc_unmount();

	memset(&g_info, 0, sizeof(g_info));
	memset(g_tracks, 0, sizeof(g_tracks));
	g_ntracks = 0;
	g_leadout_frame = 150;
	g_prov = PROV_NONE;
	g_sec_cache_idx = 0xFFFFFFFFU;
}

int nuon_disc_mount(const char *filename)
{
	nuon_disc_unmount();
	if (!filename || !filename[0]) return 0;

	const char *ext = strrchr(filename, '.');
	int ok = 0;
	if (ext && !strcasecmp(ext, ".chd"))
	{
		ok = mount_chd(filename);
	}
	else if (ext && !strcasecmp(ext, ".cue"))
	{
		ok = mount_cue(filename);
	}
	else if (ext && !strcasecmp(ext, ".cd"))
	{
		if (nuon_vdisc_mount_cd(filename))
		{
			g_prov = PROV_VDISC;
			set_single_data_cd_toc(nuon_vdisc_sectors(), false);
			ok = 1;
		}
	}
	else if (ext && !strcasecmp(ext, ".cof"))
	{
		if (nuon_vdisc_mount_cof(filename))
		{
			g_prov = PROV_VDISC;
			set_dvd_info(nuon_vdisc_sectors());
			ok = 1;
		}
	}
	else
	{
		ok = mount_iso_or_bin(filename);
	}

	if (!ok)
	{
		nuon_disc_unmount();
		return 0;
	}

	// OSD "Media Type", applied when a disc is mounted: 0 auto, 1 DVD, 2 CD, 3 audio CD
	uint32_t force = user_io_status_get("[18:17]");
	bool dvd = g_info.disc_type != NUON_DISC_CD;
	if (force == 1 && !dvd && g_info.sector_size == 2048) set_dvd_info(g_info.total_sectors);
	if (force >= 2 && dvd) set_single_data_cd_toc(g_info.total_sectors, false);
	if (force == 2) g_info.default_cdda = 0;
	if (force == 3) g_info.default_cdda = 1;

	const char *kind_str =
		(g_info.disc_type == NUON_DISC_DVD) ? "DVD" :
		g_info.raw_2352 ? "CD-ROM (raw 2352 B)" : "CD-ROM (cooked 2048 B)";
	printf("NUON: mounted %s -> %s (%u sectors, %llu bytes, tracks=%d, cdda=%d)\n",
		filename, kind_str, (unsigned)g_info.total_sectors,
		(unsigned long long)g_info.virtual_byte_size, g_info.track_count, g_info.has_cdda);
	return 1;
}

const nuon_disc_info_t *nuon_disc_get_info()
{
	return &g_info;
}

int nuon_disc_build_toc(uint8_t toc[1024])
{
	memset(toc, 0xFF, 1024);
	uint8_t flags = (uint8_t)(((g_info.disc_type & 0x03) << 2) |
	                          (g_info.default_cdda ? 0x02 : 0x00) |
	                          (g_info.raw_2352 ? 0x01 : 0x00));
	toc[5] = flags;
	toc[6] = 0x00;
	toc[7] = 0x00;

	if (g_info.disc_type != NUON_DISC_CD || g_ntracks <= 0)
		return 0;

	uint8_t first_ctrl = (g_tracks[0].type == TRK_AUDIO) ? 0x01 : 0x41;
	uint8_t last_ctrl  = (g_tracks[g_ntracks - 1].type == TRK_AUDIO) ? 0x01 : 0x41;
	uint8_t first_tnum = to_bcd((uint32_t)g_tracks[0].track_num);
	uint8_t last_tnum  = to_bcd((uint32_t)g_tracks[g_ntracks - 1].track_num);

	// Slot 0: Point A0 (first track) + byte 5 flags {[3:2]=disc_type, [1]=default_cdda, [0]=raw_2352}
	toc[0 * 8 + 0] = first_ctrl;
	toc[0 * 8 + 1] = 0xA0;
	toc[0 * 8 + 2] = first_tnum;
	toc[0 * 8 + 3] = 0x00;
	toc[0 * 8 + 4] = 0x00;
	toc[0 * 8 + 5] = flags;
	toc[0 * 8 + 6] = 0x00;
	toc[0 * 8 + 7] = 0x00;

	// Slot 1: Point A1 (last track)
	toc[1 * 8 + 0] = last_ctrl;
	toc[1 * 8 + 1] = 0xA1;
	toc[1 * 8 + 2] = last_tnum;
	toc[1 * 8 + 3] = 0x00;
	toc[1 * 8 + 4] = 0x00;
	toc[1 * 8 + 5] = 0x00;
	toc[1 * 8 + 6] = 0x00;
	toc[1 * 8 + 7] = 0x00;

	// Slot 2: Point A2 (lead-out BCD MSF)
	toc[2 * 8 + 0] = last_ctrl;
	toc[2 * 8 + 1] = 0xA2;
	toc[2 * 8 + 2] = to_bcd(g_leadout_frame / 4500U);
	toc[2 * 8 + 3] = to_bcd((g_leadout_frame / 75U) % 60U);
	toc[2 * 8 + 4] = to_bcd(g_leadout_frame % 75U);
	toc[2 * 8 + 5] = 0x00;
	toc[2 * 8 + 6] = 0x00;
	toc[2 * 8 + 7] = 0x00;

	// Slots 3 .. 3 + max_t - 1: Track 01..99 BCD MSF (unused slots >= 3 + max_t stay 0xFF)
	int max_t = std::min(g_ntracks, 99);
	for (int i = 0; i < max_t; i++)
	{
		uint8_t *slot = toc + (3 + i) * 8;
		uint32_t st = g_tracks[i].start;
		slot[0] = (g_tracks[i].type == TRK_AUDIO) ? 0x01 : 0x41;
		slot[1] = to_bcd((uint32_t)g_tracks[i].track_num);
		slot[2] = to_bcd(st / 4500U);
		slot[3] = to_bcd((st / 75U) % 60U);
		slot[4] = to_bcd(st % 75U);
		slot[5] = 0x00;
		slot[6] = 0x00;
		slot[7] = 0x00;
	}

	return 3 + max_t;
}

static void read_data_2048(void *, uint32_t lba, uint8_t out[2048])
{
	read_one_disc_sector(lba, out);
}

static bool is_dvd()
{
	return g_info.disc_type == NUON_DISC_DVD;
}

// The disc as the core reads it: raw frames back to back, frame n being physical
// sector n of a DVD or absolute frame n (150 is the first data frame) of a CD.
static void read_one_frame(uint32_t idx, uint8_t *out)
{
	if (is_dvd())
	{
		nuon_dvd_frame(out, idx, g_info.total_sectors, read_data_2048, nullptr);
		return;
	}

	bool on_disc = idx >= 150U && idx - 150U < g_info.total_sectors;
	if (g_info.raw_2352)
	{
		memset(out, 0, NUON_CD_FRAME);
		if (on_disc) read_one_disc_sector(idx - 150U, out);
	}
	else
	{
		uint8_t data[2048];
		if (on_disc) read_one_disc_sector(idx - 150U, data);
		nuon_cd_frame(out, idx, false, on_disc ? data : nullptr, on_disc ? 2048 : 0);
	}
}

void nuon_disc_read(uint64_t byte_offset, uint8_t *buf, uint32_t len)
{
	if (!len) return;
	if (g_prov == PROV_NONE || !g_info.sector_size)
	{
		memset(buf, 0, len);
		return;
	}

	const uint32_t fs = is_dvd() ? NUON_DVD_FRAME : NUON_CD_FRAME;
	for (uint32_t done = 0; done < len; )
	{
		uint64_t cur = byte_offset + done;
		uint32_t idx = (uint32_t)(cur / fs);
		uint32_t ofs = (uint32_t)(cur % fs);
		uint32_t chunk = std::min<uint32_t>(fs - ofs, len - done);

		if (g_sec_cache_idx != idx)
		{
			read_one_frame(idx, g_sec_cache);
			g_sec_cache_idx = idx;
		}
		memcpy(buf + done, g_sec_cache + ofs, chunk);
		done += chunk;
	}
}
