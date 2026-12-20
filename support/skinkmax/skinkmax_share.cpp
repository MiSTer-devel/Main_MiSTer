// Skink Max's shared folder: a folder on the MiSTer's card that Skink Max
// mounts at /media/mister, as ao486 and Minimig share one (x86_share.cpp,
// minimig_share.cpp), and the same folder: shared_folder in MiSTer.ini, or
// "shared" in the core's own folder.
//
// Skink Max's side is Linux's 9P client, v9fs, with a transport of its own
// (skinkmax_share in Skink Max's kernel), so this is a 9P2000.L server.
// Messages go one at a time through a buffer in the guest's RAM, which it
// keeps out of its caches while it's ours; a few words after the network's
// rings in its mailbox (skinkmax_enet.cpp) say where it is and when there's
// something in it. They're 64-bit little-endian words, each side writing
// only its own:
//   MAGIC    the guest's: SKM9P002 while it's mounted, 0 otherwise
//   GEN      the guest's: new at every mount
//   REQ      the guest's: messages sent; the last is in the buffer
//   HELLO    ours: the GEN we're serving; 0 once we've let go of the buffer
//   ANS      ours: messages answered; the answer is over the message
//   BUFADDR  the guest's: the buffer's physical address
//   BUFSIZE  the guest's: its size
//   REQOFF   the guest's: where in the buffer the message starts, 0-7
//   ANSOFF   ours: where the answer starts, 0-7
// The guest starts a write where its data falls on a whole word, and we start
// the answer to a read so that its data does, for the guest's copies to and
// from its pages, which go a byte at a time between places aligned unlike.
// The guest waits for its GEN in HELLO before it sends anything, so with a
// Main that hasn't got this, it finds no shared folder. The card's work is
// done on a thread of its own, so the main loop never waits for it.
//
// Nothing leaves the folder: names are one path element each, symbolic links
// are never followed, and only plain files and folders are opened. As on a FAT
// card, everything is root's, and everyone may read and write it.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <pthread.h>

#include <map>
#include <string>
#include <vector>

#include "../../cfg.h"
#include "../../file_io.h"
#include "../../shmem.h"
#include "../../user_io.h"
#include "skinkmax_share.h"

#define SH_BASE      0x1FF0D000UL   // in the network's mailbox, after its rings
#define SH_SIZE      0x1000UL

#define SH_MAGIC_OFF   0x00
#define SH_GEN_OFF     0x08
#define SH_REQ_OFF     0x10
#define SH_HELLO_OFF   0x18
#define SH_ANS_OFF     0x20
#define SH_BUFADDR_OFF 0x28
#define SH_BUFSIZE_OFF 0x30
#define SH_REQOFF_OFF  0x38
#define SH_ANSOFF_OFF  0x40

#define SH_MAGIC     0x534B4D3950303032ULL   // SKM9P002

// The guest's RAM, as it sees it and where it is in the DDR
#define GUEST_RAM      0x80000000ULL
#define GUEST_RAM_SIZE 0x1C800000ULL
#define GUEST_RAM_DDR  0x23800000UL

#define BUF_MIN  (16 * 1024)
#define BUF_MAX  (1024 * 1024)
#define IO_SIZE  (256 * 1024)   // what the card writes best at
#define PAGE     4096

// 9P2000.L's messages; a reply is its message + 1
enum
{
	TLERROR = 6, TSTATFS = 8, TLOPEN = 12, TLCREATE = 14, TSYMLINK = 16, TMKNOD = 18,
	TRENAME = 20, TREADLINK = 22, TGETATTR = 24, TSETATTR = 26, TXATTRWALK = 30,
	TXATTRCREATE = 32, TREADDIR = 40, TFSYNC = 50, TLOCK = 52, TGETLOCK = 54,
	TLINK = 70, TMKDIR = 72, TRENAMEAT = 74, TUNLINKAT = 76, TVERSION = 100,
	TAUTH = 102, TATTACH = 104, TFLUSH = 108, TWALK = 110, TREAD = 116,
	TWRITE = 118, TCLUNK = 120, TREMOVE = 122
};

#define HDR       7            // size[4] type[1] tag[2]
#define IOHDR     (HDR + 4)    // and a count[4], before a read's data
#define QTDIR     0x80
#define QTSYMLINK 0x02
#define NOFID     0xFFFFFFFFu

// open flags, as 9P2000.L has them (Linux's generic ones)
#define L_ACCMODE 0003
#define L_CREAT   0100
#define L_EXCL    0200
#define L_TRUNC   01000
#define L_APPEND  02000

// Tsetattr's valid
#define SA_SIZE      0x008
#define SA_ATIME     0x010
#define SA_MTIME     0x020
#define SA_ATIME_SET 0x080
#define SA_MTIME_SET 0x100

#define AT_REMOVEDIR_L 0x200
#define V9FS_MAGIC     0x01021997

static volatile uint8_t *sh = 0;
static int serving = 0;
static uint32_t gen = 0;
static uint64_t seen = 0;
static std::string root;      // the folder, as a full path
static int root_fd = -1;
static uint32_t msize = BUF_MIN;
static uint32_t io_size = PAGE;   // what we tell the guest to read and write at

// The guest's buffer, uncached, and ours to work in: the message and the
// answer where they are in the guest's
static volatile uint64_t *gbuf = 0;
static uint32_t gbuf_size = 0;
static uint8_t *in_mem = 0;
static uint8_t *out_mem = 0;
static const uint8_t *in_buf = 0;
static uint8_t *out_buf = 0;

struct dir_entry
{
	std::string name;
	uint64_t ino;
	uint8_t type;
};

struct fid_t
{
	std::string path;   // in the folder: "" or "a/b"
	int fd;
	int dir;            // opened as a folder
	std::vector<dir_entry> list;
};

static std::map<uint32_t, fid_t> fids;

static inline uint64_t rd64(uint32_t off) { return *(volatile uint64_t *)(sh + off); }
static inline void wr64(uint32_t off, uint64_t v) { *(volatile uint64_t *)(sh + off) = v; }

// The guest's buffer is uncached: only whole aligned words
static void from_guest(void *dst, uint32_t len)
{
	uint64_t *d = (uint64_t *)dst;
	for (uint32_t i = 0; i < (len + 7) / 8; i++) d[i] = gbuf[i];
}

static void to_guest(const void *src, uint32_t len)
{
	const uint64_t *s = (const uint64_t *)src;
	for (uint32_t i = 0; i < (len + 7) / 8; i++) gbuf[i] = s[i];
}

// A message's fields, read in turn; a short one sets bad
struct msg_in
{
	const uint8_t *p;
	uint32_t len, at;
	int bad;

	const uint8_t *take(uint32_t n)
	{
		if (bad || len - at < n) { bad = 1; return 0; }
		at += n;
		return p + at - n;
	}
	uint64_t num(int n)
	{
		const uint8_t *b = take(n);
		uint64_t v = 0;
		for (int i = n - 1; b && i >= 0; i--) v = v << 8 | b[i];
		return v;
	}
	uint8_t u8() { return (uint8_t)num(1); }
	uint16_t u16() { return (uint16_t)num(2); }
	uint32_t u32() { return (uint32_t)num(4); }
	uint64_t u64() { return num(8); }
	std::string str()
	{
		uint16_t n = u16();
		const uint8_t *b = take(n);
		return b ? std::string((const char *)b, n) : std::string();
	}
};

// The reply's, after its header; one that doesn't fit sets over
static uint32_t out_at;
static int over;

static uint8_t *put(uint32_t n)
{
	if (over || msize - out_at < n) { over = 1; return 0; }
	out_at += n;
	return out_buf + out_at - n;
}

static void put_num(uint64_t v, int n)
{
	uint8_t *b = put(n);
	for (int i = 0; b && i < n; i++, v >>= 8) b[i] = (uint8_t)v;
}

static void put8(uint8_t v) { put_num(v, 1); }
static void put16(uint16_t v) { put_num(v, 2); }
static void put32(uint32_t v) { put_num(v, 4); }
static void put64(uint64_t v) { put_num(v, 8); }

static void put_str(const std::string &s)
{
	put16((uint16_t)s.size());
	uint8_t *b = put((uint32_t)s.size());
	if (b) memcpy(b, s.data(), s.size());
}

static void put_qid(const struct stat &st)
{
	put8(S_ISDIR(st.st_mode) ? QTDIR : S_ISLNK(st.st_mode) ? QTSYMLINK : 0);
	put32(0);
	put64(st.st_ino);
}

static std::string child(const std::string &path, const std::string &name)
{
	return path.empty() ? name : path + "/" + name;
}

// A name that stays in its folder: one element, not "." or ".."
static int good_name(const std::string &name)
{
	return !name.empty() && name.size() < 256 && name != "." && name != ".." &&
	       name.find('/') == std::string::npos && name.find('\0') == std::string::npos;
}

// The folder holding a path's last element, reached an element at a time
// without following a link, and that element ("." for the folder itself).
// The caller closes it; -errno
static int parent(const std::string &path, std::string &last)
{
	if (root_fd < 0) return -ENOENT;
	int fd = fcntl(root_fd, F_DUPFD_CLOEXEC, 0);
	if (fd < 0) return -errno;
	if (path.empty())
	{
		last = ".";
		return fd;
	}

	size_t at = 0, slash;
	while ((slash = path.find('/', at)) != std::string::npos)
	{
		int next = openat(fd, path.substr(at, slash - at).c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		int err = errno;
		close(fd);
		if (next < 0) return -err;
		fd = next;
		at = slash + 1;
	}
	last = path.substr(at);
	return fd;
}

static int lstat_in(const std::string &path, struct stat *st)
{
	std::string last;
	int dfd = parent(path, last);
	if (dfd < 0) return -dfd;
	int err = fstatat(dfd, last.c_str(), st, AT_SYMLINK_NOFOLLOW) ? errno : 0;
	close(dfd);
	return err;
}

static int is_dir(const std::string &path, struct stat *st)
{
	return !lstat_in(path, st) && S_ISDIR(st->st_mode);
}

// Open a plain file or folder: never a link, a device or a pipe; -errno
static int open_plain(const std::string &path, int flags, mode_t mode)
{
	std::string last;
	int dfd = parent(path, last);
	if (dfd < 0) return dfd;
	int fd = openat(dfd, last.c_str(), flags | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, mode);
	int err = errno;
	close(dfd);
	if (fd < 0) return -err;

	struct stat st;
	if (fstat(fd, &st) || !(S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)))
	{
		close(fd);
		return -EPERM;
	}
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
	return fd;
}

// The folder a fid is at, to make or remove something in by name; -errno
static int dir_of(const fid_t &f)
{
	struct stat st;
	int fd = open_plain(f.path, O_RDONLY | O_DIRECTORY, 0);
	if (fd >= 0 && (fstat(fd, &st) || !S_ISDIR(st.st_mode)))
	{
		close(fd);
		return -ENOTDIR;
	}
	return fd;
}

static fid_t *find(uint32_t fid)
{
	auto it = fids.find(fid);
	return it == fids.end() ? 0 : &it->second;
}

static void close_fid(fid_t &f)
{
	if (f.fd >= 0) close(f.fd);
	f.fd = -1;
	f.list.clear();
}

static void drop_all(void)
{
	for (auto &p : fids) close_fid(p.second);
	fids.clear();
}

static int open_flags(uint32_t l)
{
	int f = (l & L_ACCMODE) == 1 ? O_WRONLY : (l & L_ACCMODE) == 2 ? O_RDWR : O_RDONLY;
	if (l & L_CREAT) f |= O_CREAT;
	if (l & L_EXCL) f |= O_EXCL;
	if (l & L_TRUNC) f |= O_TRUNC;
	if (l & L_APPEND) f |= O_APPEND;
	return f;
}

static int do_version(msg_in &m)
{
	uint32_t want = m.u32();
	std::string v = m.str();
	if (m.bad) return EPROTO;

	drop_all();
	msize = want < gbuf_size - 8 ? want : gbuf_size - 8;   // wherever it starts, it fits
	// a read or a write and its header fit in one message
	for (io_size = IO_SIZE; io_size > PAGE && io_size + 64 > msize; io_size /= 2) {}
	put32(msize);
	put_str(v == "9P2000.L" ? v : "unknown");
	return 0;
}

static int do_attach(msg_in &m)
{
	uint32_t fid = m.u32();
	m.u32();    // afid
	m.str();    // uname
	m.str();    // aname
	m.u32();    // n_uname
	if (m.bad) return EPROTO;
	if (find(fid)) return EBADF;

	struct stat st;
	if (!is_dir("", &st)) return ENOENT;
	fids[fid] = { "", -1, 0, {} };
	put_qid(st);
	return 0;
}

static int do_walk(msg_in &m)
{
	uint32_t fid = m.u32(), newfid = m.u32();
	uint16_t n = m.u16();
	if (m.bad || n > 16) return EPROTO;

	fid_t *f = find(fid);
	if (!f) return EBADF;
	if (newfid != fid && find(newfid)) return EBADF;

	std::string path = f->path;
	uint32_t count_at = out_at;
	put16(0);
	int done = 0;
	for (; done < n; done++)
	{
		std::string name = m.str();
		if (m.bad) return EPROTO;

		struct stat st;
		if (!is_dir(path, &st))
		{
			if (!done) return ENOTDIR;
			break;
		}

		std::string next;
		if (name == "..") next = path.find('/') == std::string::npos ? "" : path.substr(0, path.rfind('/'));
		else if (name == ".") next = path;
		else if (good_name(name)) next = child(path, name);
		else
		{
			if (!done) return ENOENT;
			break;
		}

		int err = lstat_in(next, &st);
		if (err)
		{
			if (!done) return err;
			break;
		}
		put_qid(st);
		path = next;
	}

	out_buf[count_at] = (uint8_t)done;
	out_buf[count_at + 1] = 0;
	if (done == n)
	{
		if (newfid == fid) close_fid(*f);
		fids[newfid] = { path, -1, 0, {} };
	}
	return 0;
}

static int do_lopen(msg_in &m)
{
	uint32_t fid = m.u32(), flags = m.u32();
	if (m.bad) return EPROTO;

	fid_t *f = find(fid);
	if (!f || f->fd >= 0) return EBADF;

	struct stat st;
	int err = lstat_in(f->path, &st);
	if (err) return err;
	int dir = S_ISDIR(st.st_mode);
	int fd = open_plain(f->path, dir ? O_RDONLY | O_DIRECTORY : open_flags(flags) & ~(O_CREAT | O_EXCL), 0);
	if (fd < 0) return -fd;

	f->fd = fd;
	f->dir = dir;
	fstat(fd, &st);
	put_qid(st);
	put32(0);
	return 0;
}

static int do_lcreate(msg_in &m)
{
	uint32_t fid = m.u32();
	std::string name = m.str();
	uint32_t flags = m.u32(), mode = m.u32();
	m.u32();    // gid
	if (m.bad) return EPROTO;

	fid_t *f = find(fid);
	if (!f || f->fd >= 0) return EBADF;
	if (!good_name(name)) return EINVAL;

	struct stat st;
	if (!is_dir(f->path, &st)) return ENOTDIR;

	std::string path = child(f->path, name);
	int fd = open_plain(path, open_flags(flags) | O_CREAT, (mode & 0777) | 0600);
	if (fd < 0) return -fd;

	f->path = path;
	f->fd = fd;
	f->dir = 0;
	fstat(fd, &st);
	put_qid(st);
	put32(0);
	return 0;
}

static int do_read(msg_in &m)
{
	uint32_t fid = m.u32();
	uint64_t off = m.u64();
	uint32_t count = m.u32();
	if (m.bad) return EPROTO;

	fid_t *f = find(fid);
	if (!f || f->fd < 0 || f->dir) return EBADF;

	uint32_t count_at = out_at;
	put32(0);
	if (count > msize - out_at) count = msize - out_at;
	ssize_t n = pread(f->fd, out_buf + out_at, count, (off_t)off);
	if (n < 0) return errno;
	out_at += (uint32_t)n;
	uint32_t got = (uint32_t)n;
	memcpy(out_buf + count_at, &got, 4);
	return 0;
}

static int do_write(msg_in &m)
{
	uint32_t fid = m.u32();
	uint64_t off = m.u64();
	uint32_t count = m.u32();
	const uint8_t *data = m.take(count);
	if (m.bad) return EPROTO;

	fid_t *f = find(fid);
	if (!f || f->fd < 0 || f->dir) return EBADF;

	ssize_t n = pwrite(f->fd, data, count, (off_t)off);
	if (n < 0) return errno;
	put32((uint32_t)n);
	return 0;
}

static int do_clunk(msg_in &m)
{
	uint32_t fid = m.u32();
	if (m.bad) return EPROTO;

	fid_t *f = find(fid);
	if (!f) return EBADF;
	close_fid(*f);
	fids.erase(fid);
	return 0;
}

// Remove a name from the folder a path is in
static int remove_in(const std::string &path, int dir)
{
	std::string last;
	int dfd = parent(path, last);
	if (dfd < 0) return -dfd;
	int err = unlinkat(dfd, last.c_str(), dir ? AT_REMOVEDIR : 0) ? errno : 0;
	close(dfd);
	return err;
}

static int do_remove(msg_in &m)
{
	uint32_t fid = m.u32();
	if (m.bad) return EPROTO;

	fid_t *f = find(fid);
	if (!f) return EBADF;

	struct stat st;
	int err = f->path.empty() ? EBUSY : lstat_in(f->path, &st);
	if (!err) err = remove_in(f->path, S_ISDIR(st.st_mode));

	close_fid(*f);
	fids.erase(fid);
	return err;
}

static int do_getattr(msg_in &m)
{
	uint32_t fid = m.u32();
	m.u64();    // what's asked: everything's given
	if (m.bad) return EPROTO;

	fid_t *f = find(fid);
	if (!f) return EBADF;

	struct stat st;
	int err = f->fd >= 0 ? (fstat(f->fd, &st) ? errno : 0) : lstat_in(f->path, &st);
	if (err) return err;

	// root's, and everyone's to read and write
	uint32_t mode = st.st_mode;
	if (S_ISDIR(mode)) mode |= 0777;
	else if (S_ISREG(mode)) mode |= 0666;

	put64(0x7FF);   // P9_STATS_BASIC
	put_qid(st);
	put32(mode);
	put32(0);
	put32(0);
	put64(st.st_nlink);
	put64(0);
	put64(st.st_size);
	put64(io_size);
	put64(st.st_blocks);
	put64(st.st_atim.tv_sec);
	put64(st.st_atim.tv_nsec);
	put64(st.st_mtim.tv_sec);
	put64(st.st_mtim.tv_nsec);
	put64(st.st_ctim.tv_sec);
	put64(st.st_ctim.tv_nsec);
	put64(0);
	put64(0);
	put64(0);
	put64(0);
	return 0;
}

static int do_setattr(msg_in &m)
{
	uint32_t fid = m.u32(), valid = m.u32();
	m.u32();    // mode
	m.u32();    // uid
	m.u32();    // gid
	uint64_t size = m.u64();
	uint64_t as = m.u64(), ans = m.u64(), ms = m.u64(), mns = m.u64();
	if (m.bad) return EPROTO;

	fid_t *f = find(fid);
	if (!f) return EBADF;

	// The mode and owners are the card's to say: those are let be
	if (valid & SA_SIZE)
	{
		int fd = f->fd >= 0 && !f->dir ? f->fd : open_plain(f->path, O_WRONLY, 0);
		if (fd < 0) return -fd;
		int err = ftruncate(fd, (off_t)size) ? errno : 0;
		if (fd != f->fd) close(fd);
		if (err) return err;
	}

	if (valid & (SA_ATIME | SA_MTIME))
	{
		struct timespec t[2] = { { 0, UTIME_OMIT }, { 0, UTIME_OMIT } };
		if (valid & SA_ATIME) t[0] = (valid & SA_ATIME_SET) ? timespec{ (time_t)as, (long)ans } : timespec{ 0, UTIME_NOW };
		if (valid & SA_MTIME) t[1] = (valid & SA_MTIME_SET) ? timespec{ (time_t)ms, (long)mns } : timespec{ 0, UTIME_NOW };

		std::string last;
		int dfd = parent(f->path, last);
		if (dfd < 0) return -dfd;
		int err = utimensat(dfd, last.c_str(), t, AT_SYMLINK_NOFOLLOW) ? errno : 0;
		close(dfd);
		if (err) return err;
	}
	return 0;
}

static uint8_t dirent_type(const struct stat &st)
{
	return S_ISDIR(st.st_mode) ? DT_DIR : S_ISLNK(st.st_mode) ? DT_LNK : S_ISREG(st.st_mode) ? DT_REG : DT_UNKNOWN;
}

static int do_readdir(msg_in &m)
{
	uint32_t fid = m.u32();
	uint64_t off = m.u64();
	uint32_t count = m.u32();
	if (m.bad) return EPROTO;

	fid_t *f = find(fid);
	if (!f || f->fd < 0 || !f->dir) return EBADF;

	// The folder as it was at the start, so the offsets stay put
	if (!off)
	{
		f->list.clear();
		int fd = fcntl(f->fd, F_DUPFD_CLOEXEC, 0);
		DIR *d = fd < 0 ? 0 : fdopendir(fd);
		if (!d)
		{
			int err = errno;
			if (fd >= 0) close(fd);
			return err;
		}
		rewinddir(d);
		while (struct dirent *de = readdir(d))
		{
			uint8_t type = de->d_type;
			struct stat st;
			if (type == DT_UNKNOWN && !fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW)) type = dirent_type(st);
			f->list.push_back({ de->d_name, (uint64_t)de->d_ino, type });
		}
		closedir(d);
	}

	uint32_t count_at = out_at;
	put32(0);
	if (count > msize - out_at) count = msize - out_at;
	uint32_t start = out_at;
	for (uint64_t i = off; i < f->list.size(); i++)
	{
		const dir_entry &e = f->list[i];
		uint32_t need = 13 + 8 + 1 + 2 + (uint32_t)e.name.size();
		if (out_at - start + need > count) break;
		put8(e.type == DT_DIR ? QTDIR : e.type == DT_LNK ? QTSYMLINK : 0);
		put32(0);
		put64(e.ino);
		put64(i + 1);
		put8(e.type);
		put_str(e.name);
	}
	uint32_t n = out_at - start;
	memcpy(out_buf + count_at, &n, 4);
	return 0;
}

static int do_statfs(msg_in &m)
{
	uint32_t fid = m.u32();
	if (m.bad) return EPROTO;
	if (!find(fid)) return EBADF;

	struct statvfs st;
	if (root_fd < 0) return ENOENT;
	if (fstatvfs(root_fd, &st)) return errno;
	put32(V9FS_MAGIC);
	put32((uint32_t)st.f_bsize);
	put64(st.f_blocks);
	put64(st.f_bfree);
	put64(st.f_bavail);
	put64(st.f_files);
	put64(st.f_ffree);
	put64(st.f_fsid);
	put32((uint32_t)st.f_namemax);
	return 0;
}

static int do_mkdir(msg_in &m)
{
	uint32_t dfid = m.u32();
	std::string name = m.str();
	uint32_t mode = m.u32();
	m.u32();    // gid
	if (m.bad) return EPROTO;

	fid_t *f = find(dfid);
	if (!f) return EBADF;
	if (!good_name(name)) return EINVAL;

	int dfd = dir_of(*f);
	if (dfd < 0) return -dfd;
	struct stat st;
	int err = mkdirat(dfd, name.c_str(), (mode & 0777) | 0700) || fstatat(dfd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) ? errno : 0;
	close(dfd);
	if (err) return err;
	put_qid(st);
	return 0;
}

static int do_unlinkat(msg_in &m)
{
	uint32_t dfid = m.u32();
	std::string name = m.str();
	uint32_t flags = m.u32();
	if (m.bad) return EPROTO;

	fid_t *f = find(dfid);
	if (!f) return EBADF;
	if (!good_name(name)) return EINVAL;

	int dfd = dir_of(*f);
	if (dfd < 0) return -dfd;
	int err = unlinkat(dfd, name.c_str(), (flags & AT_REMOVEDIR_L) ? AT_REMOVEDIR : 0) ? errno : 0;
	close(dfd);
	return err;
}

static int rename_in(const fid_t &from_dir, const std::string &from, const fid_t &to_dir, const std::string &to)
{
	if (!good_name(from) || !good_name(to)) return EINVAL;

	int a_fd = dir_of(from_dir);
	if (a_fd < 0) return -a_fd;
	int b_fd = dir_of(to_dir);
	if (b_fd < 0)
	{
		close(a_fd);
		return -b_fd;
	}
	int err = renameat(a_fd, from.c_str(), b_fd, to.c_str()) ? errno : 0;
	close(a_fd);
	close(b_fd);
	if (err) return err;

	// fids at the old name, or in it, are at the new one now
	std::string a = child(from_dir.path, from), b = child(to_dir.path, to);
	for (auto &p : fids)
	{
		std::string &path = p.second.path;
		if (path == a) path = b;
		else if (path.compare(0, a.size() + 1, a + "/") == 0) path = b + path.substr(a.size());
	}
	return 0;
}

static int do_renameat(msg_in &m)
{
	uint32_t ofid = m.u32();
	std::string from = m.str();
	uint32_t nfid = m.u32();
	std::string to = m.str();
	if (m.bad) return EPROTO;

	fid_t *a = find(ofid), *b = find(nfid);
	if (!a || !b) return EBADF;
	return rename_in(*a, from, *b, to);
}

static int do_rename(msg_in &m)
{
	uint32_t fid = m.u32(), dfid = m.u32();
	std::string to = m.str();
	if (m.bad) return EPROTO;

	fid_t *f = find(fid), *d = find(dfid);
	if (!f || !d) return EBADF;
	if (f->path.empty()) return EBUSY;

	size_t slash = f->path.rfind('/');
	fid_t dir = { slash == std::string::npos ? "" : f->path.substr(0, slash), -1, 0, {} };
	std::string name = slash == std::string::npos ? f->path : f->path.substr(slash + 1);
	return rename_in(dir, name, *d, to);
}

static int do_fsync(msg_in &m)
{
	uint32_t fid = m.u32();
	uint32_t data = m.u32();
	if (m.bad) return EPROTO;

	fid_t *f = find(fid);
	if (!f || f->fd < 0) return EBADF;
	if (data ? fdatasync(f->fd) : fsync(f->fd)) return errno;
	return 0;
}

static int do_readlink(msg_in &m)
{
	uint32_t fid = m.u32();
	if (m.bad) return EPROTO;

	fid_t *f = find(fid);
	if (!f) return EBADF;

	std::string last;
	int dfd = parent(f->path, last);
	if (dfd < 0) return -dfd;
	char target[1024];
	ssize_t n = readlinkat(dfd, last.c_str(), target, sizeof(target));
	int err = errno;
	close(dfd);
	if (n < 0) return err;
	if (n == sizeof(target)) return ENAMETOOLONG;
	put_str(std::string(target, n));
	return 0;
}

static int do_symlink(msg_in &m)
{
	uint32_t dfid = m.u32();
	std::string name = m.str(), target = m.str();
	m.u32();    // gid
	if (m.bad) return EPROTO;

	fid_t *f = find(dfid);
	if (!f) return EBADF;
	if (!good_name(name) || target.empty() || target.find('\0') != std::string::npos) return EINVAL;

	int dfd = dir_of(*f);
	if (dfd < 0) return -dfd;
	struct stat st;
	int err = symlinkat(target.c_str(), dfd, name.c_str()) || fstatat(dfd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) ? errno : 0;
	close(dfd);
	if (err) return err;
	put_qid(st);
	return 0;
}

static int do_link(msg_in &m)
{
	uint32_t dfid = m.u32(), fid = m.u32();
	std::string name = m.str();
	if (m.bad) return EPROTO;

	fid_t *d = find(dfid), *f = find(fid);
	if (!d || !f) return EBADF;
	if (!good_name(name) || f->path.empty()) return EINVAL;

	std::string last;
	int sfd = parent(f->path, last);
	if (sfd < 0) return -sfd;
	int dfd = dir_of(*d);
	if (dfd < 0)
	{
		close(sfd);
		return -dfd;
	}
	int err = linkat(sfd, last.c_str(), dfd, name.c_str(), 0) ? errno : 0;
	close(sfd);
	close(dfd);
	return err;
}

static int do_lock(msg_in &m)
{
	uint32_t fid = m.u32();
	if (m.bad) return EPROTO;
	if (!find(fid)) return EBADF;

	// one machine uses the folder, and its own locks are its kernel's
	put8(0);    // P9_LOCK_SUCCESS
	return 0;
}

static int do_getlock(msg_in &m)
{
	uint32_t fid = m.u32();
	m.u8();     // type
	uint64_t start = m.u64(), len = m.u64();
	uint32_t proc = m.u32();
	std::string client = m.str();
	if (m.bad) return EPROTO;
	if (!find(fid)) return EBADF;

	put8(2);    // F_UNLCK: nobody else holds it
	put64(start);
	put64(len);
	put32(proc);
	put_str(client);
	return 0;
}

// One message at in_buf, its answer to out_buf; the answer's length
static uint32_t answer(uint32_t len)
{
	msg_in m = { in_buf, len, HDR, 0 };
	uint8_t type = in_buf[4];
	out_at = HDR;
	over = 0;

	int err;
	switch (type)
	{
	case TVERSION:  err = do_version(m); break;
	case TATTACH:   err = do_attach(m); break;
	case TWALK:     err = do_walk(m); break;
	case TLOPEN:    err = do_lopen(m); break;
	case TLCREATE:  err = do_lcreate(m); break;
	case TREAD:     err = do_read(m); break;
	case TWRITE:    err = do_write(m); break;
	case TCLUNK:    err = do_clunk(m); break;
	case TREMOVE:   err = do_remove(m); break;
	case TGETATTR:  err = do_getattr(m); break;
	case TSETATTR:  err = do_setattr(m); break;
	case TREADDIR:  err = do_readdir(m); break;
	case TSTATFS:   err = do_statfs(m); break;
	case TMKDIR:    err = do_mkdir(m); break;
	case TUNLINKAT: err = do_unlinkat(m); break;
	case TRENAMEAT: err = do_renameat(m); break;
	case TRENAME:   err = do_rename(m); break;
	case TFSYNC:    err = do_fsync(m); break;
	case TREADLINK: err = do_readlink(m); break;
	case TSYMLINK:  err = do_symlink(m); break;
	case TLINK:     err = do_link(m); break;
	case TLOCK:     err = do_lock(m); break;
	case TGETLOCK:  err = do_getlock(m); break;
	case TFLUSH:    err = 0; break;   // one at a time: nothing's waiting to be flushed
	case TMKNOD:    err = EPERM; break;
	case TAUTH:     err = EOPNOTSUPP; break;
	default:        err = EOPNOTSUPP; break;   // extended attributes, and the rest
	}

	if (!err && over) err = EMSGSIZE;
	if (err)
	{
		out_at = HDR;
		over = 0;
		put32((uint32_t)err);
		type = TLERROR;
	}

	uint32_t n = out_at;
	memcpy(out_buf, &n, 4);
	out_buf[4] = type + 1;
	out_buf[5] = in_buf[5];
	out_buf[6] = in_buf[6];
	return n;
}

static void find_folder(void)
{
	std::string path = cfg.shared_folder[0] == '/' ? std::string(cfg.shared_folder)
	                   : std::string(HomeDir()) + "/" + (cfg.shared_folder[0] ? cfg.shared_folder : "shared");
	while (path.size() > 1 && path.back() == '/') path.pop_back();

	FileCreatePath(path.c_str());
	root = getFullPath(path.c_str());
	if (root_fd >= 0) close(root_fd);
	root_fd = open(root.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
	if (root_fd < 0) printf("[skinkmax-share] no shared folder at %s\n", root.c_str());
	else printf("[skinkmax-share] the shared folder is %s\n", root.c_str());
}

// The guest's buffer, if it's somewhere we may write
static int map_guest(void)
{
	uint64_t addr = rd64(SH_BUFADDR_OFF);
	uint64_t size = rd64(SH_BUFSIZE_OFF);

	if (addr % PAGE || size % PAGE || size < BUF_MIN || size > BUF_MAX ||
	    addr < GUEST_RAM || addr - GUEST_RAM > GUEST_RAM_SIZE - size)
	{
		printf("[skinkmax-share] no buffer at %llx, %llu bytes\n", (unsigned long long)addr,
		       (unsigned long long)size);
		return 0;
	}

	gbuf = (volatile uint64_t *)shmem_map(GUEST_RAM_DDR + (uint32_t)(addr - GUEST_RAM), (uint32_t)size);
	if (!gbuf)
	{
		printf("[skinkmax-share] shmem_map failed\n");
		return 0;
	}
	gbuf_size = (uint32_t)size;
	return 1;
}

static void unmap_guest(void)
{
	if (gbuf) shmem_unmap((void *)gbuf, gbuf_size);
	gbuf = 0;
	gbuf_size = 0;
}

// A message on the worker's thread: while it's there, nobody else touches
// the fids or the buffer
static pthread_t worker;
static pthread_mutex_t work_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work_cond = PTHREAD_COND_INITIALIZER;
static int busy = 0;

static void serve(void)
{
	uint32_t off = (uint32_t)rd64(SH_REQOFF_OFF);
	uint64_t head[2] = { gbuf[0], gbuf[1] };
	uint32_t len = 0;
	if (off < 8) memcpy(&len, (uint8_t *)head + off, 4);
	if (off >= 8 || len < HDR || len > gbuf_size - off)
	{
		printf("[skinkmax-share] a message of %u bytes at %u\n", len, off);
		memset(in_mem, 0, 8 + HDR);
		off = 0;
		len = HDR;
	}
	else from_guest(in_mem, off + len);
	in_buf = in_mem + off;

	// a read's data on a whole word
	uint8_t type = in_buf[4];
	uint32_t at = (type == TREAD || type == TREADDIR) ? 8 - IOHDR % 8 : 0;
	out_buf = out_mem + at;
	uint32_t n = answer(len);

	// the guest that sent it may have gone, and its buffer with it
	if (rd64(SH_MAGIC_OFF) != SH_MAGIC || (uint32_t)rd64(SH_GEN_OFF) != gen) return;
	to_guest(out_mem, at + n);
	wr64(SH_ANSOFF_OFF, at);
	__sync_synchronize();
	wr64(SH_ANS_OFF, seen);
}

static void *work(void *)
{
	pthread_mutex_lock(&work_lock);
	while (1)
	{
		while (!__atomic_load_n(&busy, __ATOMIC_ACQUIRE)) pthread_cond_wait(&work_cond, &work_lock);
		pthread_mutex_unlock(&work_lock);
		serve();
		pthread_mutex_lock(&work_lock);
		__atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
	}
	return 0;
}

void skinkmax_share_start(void)
{
	if (!sh) sh = (volatile uint8_t *)shmem_map(SH_BASE, SH_SIZE);
	if (!in_mem) in_mem = (uint8_t *)malloc(BUF_MAX);
	if (!out_mem) out_mem = (uint8_t *)malloc(BUF_MAX);
	static int started = 0;
	if (!started && sh && in_mem && out_mem) started = !pthread_create(&worker, 0, work, 0);
	if (!started)
	{
		printf("[skinkmax-share] can't start\n");
		sh = 0;
		return;
	}
	find_folder();
	serving = 0;
}

void skinkmax_share_stop(void)
{
	while (__atomic_load_n(&busy, __ATOMIC_ACQUIRE)) usleep(1000);
	drop_all();
	unmap_guest();
	serving = 0;
}

void skinkmax_share_poll(void)
{
	if (!sh || __atomic_load_n(&busy, __ATOMIC_ACQUIRE)) return;

	if (rd64(SH_MAGIC_OFF) != SH_MAGIC)
	{
		if (serving)
		{
			drop_all();
			unmap_guest();
			serving = 0;
		}
		// the guest's buffer is its own again
		if (rd64(SH_HELLO_OFF)) wr64(SH_HELLO_OFF, 0);
		return;
	}

	uint32_t g = (uint32_t)rd64(SH_GEN_OFF);
	if (!serving && g == gen) return;   // a buffer we can't use: wait for another mount
	if (!serving || g != gen)
	{
		drop_all();
		unmap_guest();
		serving = 0;
		gen = g;
		// A mount an earlier Main served is the last core's: loading the core
		// started the guest again, and its buffer may be anything now
		if ((uint32_t)rd64(SH_HELLO_OFF) == g || !map_guest()) return;
		seen = rd64(SH_REQ_OFF);
		wr64(SH_ANS_OFF, seen);
		__sync_synchronize();
		wr64(SH_HELLO_OFF, g);
		serving = 1;
		msize = gbuf_size - 8;
		return;
	}

	uint64_t req = rd64(SH_REQ_OFF);
	if (req == seen) return;
	seen = req;
	__sync_synchronize();

	pthread_mutex_lock(&work_lock);
	__atomic_store_n(&busy, 1, __ATOMIC_RELEASE);
	pthread_cond_signal(&work_cond);
	pthread_mutex_unlock(&work_lock);
}
