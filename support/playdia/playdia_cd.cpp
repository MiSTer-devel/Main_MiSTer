#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <sstream>
#include <string>
#include <vector>

#include "../../file_io.h"
#include "../chd/mister_chd.h"
#include "playdia_cd.h"

#define SECTOR        PLAYDIA_CD_SECTOR
#define MAX_TRACKS    99
#define CUE_BATCH     8                   // sectors per BIN read
#define MAX_FRAMES    (100 * 60 * 75)
#define MAX_CUE_BYTES (1024 * 1024)
#define RING_SECTORS  1024                // 2.4 MB, about 13 s of 1x CD; a power of two
#define KEPT_BEHIND   32                  // for retries and short seeks back

struct cd_track
{
	playdia_cd_track toc;
	int stored, stored_end;  // the LBAs with bytes in the image
	int fd;                  // CUE: its BIN
	off_t offset;            // CUE: byte offset of `stored` in the BIN
	int frame;               // CHD: frame of `stored`
};

struct cd_disc
{
	cd_track tracks[MAX_TRACKS];
	playdia_cd_track toc[MAX_TRACKS];
	int ntracks;
	int fds[MAX_TRACKS];
	int nfds;
	toc_t chd;               // chd.chd_f is set for a CHD
	uint8_t *hunk;
	int hunknum;
	uint8_t cache[CUE_BATCH * SECTOR];
	int cache_lba, cache_count;
};

struct cd_entry
{
	int lba;
	int filled;
	int status;
	uint8_t data[SECTOR];
};

// One disc's read-ahead. Only its thread reads the disc's sectors. Once stopped, the
// thread owns the reader and frees it with the disc when its last read returns.
struct cd_reader
{
	cd_disc *disc;
	pthread_mutex_t lock;
	pthread_cond_t wake;
	cd_entry *ring;          // RING_SECTORS entries; freed at stop
	int position;            // the sector the core asked for last
	int paused;              // a read failed: wait for the core's next request
	int stop;
};

static cd_reader *current;

static bool fail(const std::string &path, const std::string &why)
{
	printf("Playdia: %s: %s\n", path.c_str(), why.c_str());
	return false;
}

static bool file_size(int fd, off_t &size)
{
	struct stat st;
	if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) return false;
	size = st.st_size;
	return true;
}

static int read_exact(int fd, void *out, size_t size, off_t offset)
{
	char *data = (char *)out;
	while (size)
	{
		ssize_t count = pread(fd, data, size, offset);
		if (count < 0)
		{
			if (errno == EINTR) continue;
			return PLAYDIA_CD_IO_ERROR;
		}
		if (!count) return PLAYDIA_CD_TRUNCATED;
		data += count;
		size -= count;
		offset += count;
	}
	return PLAYDIA_CD_RAW;
}

static std::string absolute_path(const std::string &path)
{
	char *resolved = realpath(path.c_str(), NULL);
	std::string out = resolved ? resolved : "";
	free(resolved);
	return out;
}

static void free_disc(cd_disc *disc)
{
	for (int i = 0; i < disc->nfds; i++) close(disc->fds[i]);
	if (disc->chd.chd_f) chd_close(disc->chd.chd_f);
	free(disc->hunk);
	delete disc;
}

// CUE sheets: one or more BINARY files of raw 2352-byte sectors.

struct cue_index { unsigned number; int frame; };

struct cue_track
{
	unsigned number;
	int mode;
	std::vector<cue_index> indexes;
	int pregap = -1, postgap = -1;

	int index01() const { return indexes[indexes.front().number == 0 ? 1 : 0].frame; }
};

struct cue_file
{
	std::string name;
	std::vector<cue_track> tracks;
};

static void uppercase(std::string &word)
{
	for (auto &c : word) c = (char)toupper((unsigned char)c);
}

static int two_digits(const std::string &text, size_t offset)
{
	const char a = text[offset], b = text[offset + 1];
	if (a < '0' || a > '9' || b < '0' || b > '9') return -1;
	return (a - '0') * 10 + b - '0';
}

static int msf_frames(const std::string &msf)
{
	if (msf.size() != 8 || msf[2] != ':' || msf[5] != ':') return -1;
	const int m = two_digits(msf, 0), s = two_digits(msf, 3), f = two_digits(msf, 6);
	if (m < 0 || s < 0 || s >= 60 || f < 0 || f >= 75) return -1;
	return (m * 60 + s) * 75 + f;
}

static bool file_args(std::istringstream &in, std::string &name)
{
	in >> std::ws;
	if (in.peek() == '"')
	{
		in.get();
		if (!std::getline(in, name, '"') || in.eof() || !isspace((unsigned char)in.peek())) return false;
	}
	else
	{
		in >> name;
		if (name.find('"') != std::string::npos) return false;
	}
	std::string type, extra;
	if (name.empty() || !(in >> type) || in >> extra) return false;
	uppercase(type);
	return type == "BINARY";
}

static bool has_index01(const cue_track *track)
{
	return track && !track->indexes.empty() && track->indexes.back().number >= 1;
}

static bool cue_error(const std::string &path, unsigned line, const char *why)
{
	return fail(path + ":" + std::to_string(line), why);
}

static bool parse_cue(const std::string &text, const std::string &path, std::vector<cue_file> &files)
{
	std::istringstream cue(text);
	std::string line;
	unsigned n = 0;
	int track_count = 0;
	cue_track *track = nullptr;

	while (std::getline(cue, line))
	{
		if (++n == 1 && line.compare(0, 3, "\xef\xbb\xbf") == 0) line.erase(0, 3);
		std::istringstream in(line);
		std::string directive, arg, value, extra;
		if (!(in >> directive)) continue;
		uppercase(directive);

		if (directive == "FILE")
		{
			if (!files.empty() && !has_index01(track)) return cue_error(path, n, "previous FILE needs a track with INDEX 01");
			if (!file_args(in, arg)) return cue_error(path, n, "expected FILE <name> BINARY");
			files.push_back({arg, {}});
			track = nullptr;
		}
		else if (directive == "TRACK")
		{
			if (files.empty() || (track && !has_index01(track)))
				return cue_error(path, n, "TRACK needs a FILE and preceding tracks need INDEX 01");
			if (!(in >> arg >> value) || in >> extra || arg.size() != 2 || two_digits(arg, 0) != track_count + 1)
				return cue_error(path, n, "expected consecutive TRACK numbers from 01");
			uppercase(value);
			int mode;
			if (value == "AUDIO") mode = PLAYDIA_CD_AUDIO;
			else if (value == "MODE2/2352") mode = PLAYDIA_CD_MODE2;
			else if (value == "MODE1/2352") mode = PLAYDIA_CD_MODE1;
			else return cue_error(path, n, "unsupported TRACK mode");
			cue_track spec;
			spec.number = ++track_count;
			spec.mode = mode;
			files.back().tracks.push_back(spec);
			track = &files.back().tracks.back();
		}
		else if (directive == "INDEX")
		{
			if (!track || track->postgap >= 0 || !(in >> arg >> value) || in >> extra || arg.size() != 2)
				return cue_error(path, n, "expected INDEX inside a TRACK before POSTGAP");
			const int number = two_digits(arg, 0), frame = msf_frames(value);
			if (number < 0 || frame < 0) return cue_error(path, n, "invalid INDEX number or MM:SS:FF");
			const auto &indexes = track->indexes;
			if (indexes.empty() ? number > 1 : (unsigned)number != indexes.back().number + 1 || frame <= indexes.back().frame)
				return cue_error(path, n, "INDEX numbers and source times are out of order");
			track->indexes.push_back({(unsigned)number, frame});
		}
		else if (directive == "PREGAP" || directive == "POSTGAP")
		{
			if (!track || !(in >> value) || in >> extra || msf_frames(value) < 0)
				return cue_error(path, n, "expected a TRACK gap in MM:SS:FF");
			if (directive == "PREGAP" && track->indexes.empty() && track->pregap < 0) track->pregap = msf_frames(value);
			else if (directive == "POSTGAP" && has_index01(track) && track->postgap < 0) track->postgap = msf_frames(value);
			else return cue_error(path, n, "duplicate or misplaced gap");
		}
		else if (directive != "REM" && directive != "CATALOG" && directive != "TITLE" &&
		         directive != "PERFORMER" && directive != "SONGWRITER" && directive != "ISRC")
		{
			return cue_error(path, n, "unsupported CUE directive");
		}
	}
	if (!has_index01(track)) return cue_error(path, n, "expected a final track with INDEX 01");
	return true;
}

// Each FILE must be a relative path inside the CUE's folder.
static bool load_cue(const std::string &cue_path, cd_disc *disc)
{
	const std::string path = cue_path.find('\0') == std::string::npos ? absolute_path(cue_path) : "";
	if (path.empty()) return fail(cue_path, "cannot resolve CUE path");
	const int cue_fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	off_t size = 0;
	std::string text;
	if (file_size(cue_fd, size) && size > 0 && size <= MAX_CUE_BYTES)
	{
		text.resize(size);
		if (read_exact(cue_fd, &text[0], text.size(), 0) != PLAYDIA_CD_RAW) text.clear();
	}
	if (cue_fd >= 0) close(cue_fd);
	if (text.empty() || text.find('\0') != std::string::npos) return fail(path, "unreadable CUE text");

	std::vector<cue_file> specs;
	if (!parse_cue(text, path, specs)) return false;
	const std::string folder = path.substr(0, path.find_last_of('/') + 1);
	int cursor = 0;
	for (auto &file : specs)
	{
		for (auto &c : file.name) if (c == '\\') c = '/';
		const std::string bin = file.name.front() == '/' || (file.name.size() >= 2 && file.name[1] == ':') ?
		                        "" : absolute_path(folder + file.name);
		if (bin.empty() || bin.compare(0, folder.size(), folder) != 0)
			return fail(path, "FILE must name an existing relative path inside the CUE directory: " + file.name);
		const int fd = open(bin.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
		if (fd >= 0) disc->fds[disc->nfds++] = fd;
		if (!file_size(fd, size)) return fail(bin, "unreadable BIN");
		if (size <= 0 || size % SECTOR || size / SECTOR > MAX_FRAMES) return fail(bin, "invalid 2352-byte sector length");

		for (size_t i = 0; i < file.tracks.size(); i++)
		{
			const auto &spec = file.tracks[i];
			const bool first = !disc->ntracks;
			const int index01 = spec.index01();
			// A split BIN can start with a stored pregap even without INDEX 00.
			const int start = spec.indexes.front().number == 0 ? spec.indexes.front().frame : !first && i == 0 ? 0 : index01;
			const int end = i + 1 == file.tracks.size() ? (int)(size / SECTOR) : file.tracks[i + 1].indexes.front().frame;
			if (end > size / SECTOR || spec.indexes.back().frame >= end)
				return fail(bin, "INDEX outside stored extent of track " + std::to_string(spec.number));

			const int pregap = std::max(0, spec.pregap), postgap = std::max(0, spec.postgap);
			if (first) cursor = -(pregap + index01 - start);
			cd_track *track = &disc->tracks[disc->ntracks++];
			track->toc.number = spec.number;
			track->toc.mode = spec.mode;
			track->toc.first = cursor;
			track->stored = cursor + pregap;
			track->toc.index01 = track->stored + index01 - start;
			track->stored_end = track->stored + end - start;
			track->toc.end = track->stored_end + postgap;
			track->fd = fd;
			track->offset = (off_t)start * SECTOR;
			cursor = track->toc.end;
			if (cursor - disc->tracks[0].toc.first > MAX_FRAMES) return fail(path, "disc span exceeds 100 minutes");
		}
	}
	return true;
}

// CHD through Main's shared loader. LBA 0 is track 1's INDEX 01; the loader counts a
// pregap that is not stored into the previous track, and keeps only the last postgap.
static bool load_chd(const std::string &path, cd_disc *disc)
{
	toc_t *toc = &disc->chd;
	if (mister_load_chd(path.c_str(), toc) != CHDERR_NONE)
	{
		toc->chd_f = NULL;
		return fail(path, "unreadable CHD");
	}
	if (toc->last <= 0) return fail(path, "no CD tracks in the CHD");
	disc->hunk = (uint8_t *)malloc(toc->chd_hunksize);
	if (!disc->hunk) return fail(path, "no memory for a CHD hunk");
	const int base = toc->tracks[0].start;
	for (int i = 0; i < toc->last; i++)
	{
		const cd_track_t *ct = &toc->tracks[i];
		if (ct->sector_size != SECTOR) return fail(path, "expected raw 2352-byte sectors");
		const int gap = ct->indexes[1];
		const bool stored_gap = ct->start - (i ? toc->tracks[i - 1].end : 0) == gap;

		cd_track *track = &disc->tracks[disc->ntracks++];
		track->toc.number = i + 1;
		track->toc.mode = ct->type == TT_CDDA ? PLAYDIA_CD_AUDIO : ct->type == TT_MODE1 ? PLAYDIA_CD_MODE1 : PLAYDIA_CD_MODE2;
		track->toc.index01 = ct->start - base;
		track->toc.first = track->toc.index01 - gap;
		track->stored = stored_gap ? track->toc.first : track->toc.index01;
		track->stored_end = ct->end - base;
		track->frame = track->stored + base + ct->offset;
		track->fd = -1;
		if (i)
		{
			cd_track *prev = track - 1;
			prev->toc.end = track->toc.first;
			prev->stored_end = std::min(prev->stored_end, track->toc.first);
		}
	}
	disc->tracks[disc->ntracks - 1].toc.end = toc->end - base;
	return true;
}

static int read_sector(cd_disc *disc, int lba, uint8_t *out)
{
	if (lba < disc->tracks[0].toc.first || lba >= disc->tracks[disc->ntracks - 1].toc.end) return PLAYDIA_CD_UNMAPPED;
	const cd_track *track = &disc->tracks[disc->ntracks - 1];
	while (lba < track->toc.first) track--;
	if (lba < track->stored) return PLAYDIA_CD_PREGAP;
	if (lba >= track->stored_end) return PLAYDIA_CD_POSTGAP;

	if (disc->chd.chd_f)
	{
		chd_error err = mister_chd_read_sector(disc->chd.chd_f, track->frame + lba - track->stored, 0, 0, SECTOR,
		                                       out, disc->hunk, &disc->hunknum);
		if (err != CHDERR_NONE)
		{
			disc->hunknum = -1;
			return err == CHDERR_HUNK_OUT_OF_RANGE ? PLAYDIA_CD_TRUNCATED : PLAYDIA_CD_IO_ERROR;
		}
		// CHD CDDA words are big-endian; BINARY CUE and PDS1 bytes are little-endian.
		if (track->toc.mode == PLAYDIA_CD_AUDIO)
		{
			for (int i = 0; i < SECTOR; i += 2)
			{
				uint8_t b = out[i];
				out[i] = out[i + 1];
				out[i + 1] = b;
			}
		}
		return PLAYDIA_CD_RAW;
	}

	const off_t offset = track->offset + (off_t)(lba - track->stored) * SECTOR;
	if (lba < disc->cache_lba || lba >= disc->cache_lba + disc->cache_count)
	{
		const int count = std::min(CUE_BATCH, track->stored_end - lba);
		disc->cache_lba = lba;
		disc->cache_count = 0;
		if (count > 1)
		{
			ssize_t bytes = pread(track->fd, disc->cache, count * SECTOR, offset);
			if (bytes >= SECTOR) disc->cache_count = bytes / SECTOR;
		}
	}
	if (!disc->cache_count)
	{
		int status = read_exact(track->fd, disc->cache, SECTOR, offset);
		if (status != PLAYDIA_CD_RAW) return status;
		disc->cache_lba = lba;
		disc->cache_count = 1;
	}
	memcpy(out, disc->cache + (lba - disc->cache_lba) * SECTOR, SECTOR);
	return PLAYDIA_CD_RAW;
}

static cd_entry *entry_at(cd_reader *r, int lba)
{
	return &r->ring[(uint32_t)lba & (RING_SECTORS - 1)];
}

static int holds(cd_reader *r, int lba)
{
	cd_entry *e = entry_at(r, lba);
	return e->filled && e->lba == lba;
}

// The core's sector first, even off the disc, then the rest of the window up to the lead-out.
static int next_wanted(cd_reader *r, int *lba)
{
	if (r->paused) return 0;
	const int end = std::min(r->position + RING_SECTORS - KEPT_BEHIND, r->disc->tracks[r->disc->ntracks - 1].toc.end);
	for (*lba = r->position; *lba == r->position || *lba < end; (*lba)++)
		if (!holds(r, *lba)) return 1;
	return 0;
}

static void *read_ahead(void *arg)
{
	cd_reader *r = (cd_reader *)arg;
	pthread_mutex_lock(&r->lock);
	while (!r->stop)
	{
		int lba;
		if (!next_wanted(r, &lba))
		{
			pthread_cond_wait(&r->wake, &r->lock);
			continue;
		}
		pthread_mutex_unlock(&r->lock);
		uint8_t sector[SECTOR];
		int status = read_sector(r->disc, lba, sector);
		pthread_mutex_lock(&r->lock);
		if (r->stop) break;
		// A failure is kept only for the sector the core is asking for, so a fault that
		// clears is never answered from a failure read ahead.
		if (status == PLAYDIA_CD_IO_ERROR || status == PLAYDIA_CD_TRUNCATED)
		{
			r->paused = 1;
			if (lba != r->position) continue;
		}
		cd_entry *entry = entry_at(r, lba);
		entry->lba = lba;
		entry->filled = 1;
		entry->status = status;
		if (status == PLAYDIA_CD_RAW) memcpy(entry->data, sector, SECTOR);
	}
	pthread_mutex_unlock(&r->lock);

	pthread_mutex_destroy(&r->lock);
	pthread_cond_destroy(&r->wake);
	free_disc(r->disc);
	free(r);
	return NULL;
}

int playdia_cd_load(const char *filename)
{
	const std::string path = getFullPath(filename);
	const char *ext = strrchr(path.c_str(), '.');
	cd_disc *disc = new cd_disc();
	disc->hunknum = -1;
	bool ok = false;
	if (ext && !strcasecmp(ext, ".chd")) ok = load_chd(path, disc);
	else if (ext && !strcasecmp(ext, ".cue")) ok = load_cue(path, disc);
	else fail(path, "expected a CUE or CHD file");

	cd_reader *r = ok ? (cd_reader *)calloc(1, sizeof(cd_reader)) : NULL;
	if (r) r->ring = (cd_entry *)calloc(RING_SECTORS, sizeof(cd_entry));
	if (!r || !r->ring)
	{
		if (ok) fail(path, "no memory for the disc reader");
		if (r) free(r);
		free_disc(disc);
		return 0;
	}
	for (int i = 0; i < disc->ntracks; i++) disc->toc[i] = disc->tracks[i].toc;
	r->disc = disc;
	pthread_mutex_init(&r->lock, NULL);
	pthread_cond_init(&r->wake, NULL);

	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
#ifdef __linux__
	// Main's loop runs alone on core 1; worker threads run on core 0.
	cpu_set_t set;
	CPU_ZERO(&set);
	CPU_SET(0, &set);
	pthread_attr_setaffinity_np(&attr, sizeof(set), &set);
#endif
	pthread_t thread;
	const int err = pthread_create(&thread, &attr, read_ahead, r);
	pthread_attr_destroy(&attr);
	if (err)
	{
		fail(path, std::string("cannot start the disc reader: ") + strerror(err));
		pthread_mutex_destroy(&r->lock);
		pthread_cond_destroy(&r->wake);
		free(r->ring);
		free(r);
		free_disc(disc);
		return 0;
	}

	playdia_cd_unload();
	current = r;
	return 1;
}

// A thread still blocked in a read keeps only the disc until the read returns.
void playdia_cd_unload()
{
	if (!current) return;
	pthread_mutex_lock(&current->lock);
	current->stop = 1;
	free(current->ring);
	current->ring = NULL;
	pthread_cond_signal(&current->wake);
	pthread_mutex_unlock(&current->lock);
	current = NULL;
}

int playdia_cd_tracks(const playdia_cd_track **tracks)
{
	if (!current) return 0;
	if (tracks) *tracks = current->disc->toc;
	return current->disc->ntracks;
}

int playdia_cd_take(int lba, uint8_t *sector)
{
	if (!current) return PLAYDIA_CD_UNMAPPED;
	cd_reader *r = current;
	pthread_mutex_lock(&r->lock);
	if (lba != r->position || !holds(r, lba))
	{
		r->position = lba;
		r->paused = 0;
		pthread_cond_signal(&r->wake);
	}
	int status = PLAYDIA_CD_MISS;
	if (holds(r, lba))
	{
		cd_entry *entry = entry_at(r, lba);
		status = entry->status;
		if (status == PLAYDIA_CD_RAW) memcpy(sector, entry->data, SECTOR);
		if (status == PLAYDIA_CD_IO_ERROR || status == PLAYDIA_CD_TRUNCATED) entry->filled = 0;
	}
	pthread_mutex_unlock(&r->lock);
	return status;
}
