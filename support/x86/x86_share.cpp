/*
 * Copyright (c) 2020, Alexey Melnikov
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * * Redistributions of source code must retain the above copyright notice, this
 *   list of conditions and the following disclaimer.
 *
 * * Redistributions in binary form must reproduce the above copyright notice,
 *   this list of conditions and the following disclaimer in the documentation
 *   and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <stdbool.h>
#include <fcntl.h>
#include <sys/statvfs.h>
#include <sys/stat.h>
#include <dirent.h>
#include <ctype.h>
#include <time.h>

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../../hardware.h"
#include "../../user_io.h"
#include "../../file_io.h"
#include "../../cfg.h"
#include "../../shmem.h"

#define SHMEM_ADDR      0x300CE000
#define SHMEM_SIZE      0x2000
static uint8_t *shmem = 0;

#define REQUEST_FLG     0
#define REQUEST_BUFFER  4
#define HDRLEN          8
#define MAX_DATA        (SHMEM_SIZE-REQUEST_BUFFER-HDRLEN-1)
#define DATA_BUFFER     (REQUEST_BUFFER+66)

//#define DEBUG

#ifdef DEBUG
	#define dbg_print printf
	#define dbg_hexdump hexdump
#else
	#define dbg_print(x,...) void()
	#define dbg_hexdump(x,...) void()
#endif

enum AL_SUBFUNCTIONS {
	AL_RMDIR      = 0x01,
	AL_MKDIR      = 0x03,
	AL_CHDIR      = 0x05,
	AL_CLOSE      = 0x06,
	AL_READ       = 0x08,
	AL_WRITE      = 0x09,
	AL_LOCK       = 0x0A,
	AL_DISKSPACE  = 0x0C,
	AL_SETATTR    = 0x0E,
	AL_GETATTR    = 0x0F,
	AL_RENAME     = 0x11,
	AL_DELETE     = 0x13,
	AL_OPEN       = 0x16,
	AL_CREATE     = 0x17,
	AL_FINDFIRST  = 0x1B,
	AL_FINDNEXT   = 0x1C,
	AL_SKFMEND    = 0x21,
	AL_QUALIFY    = 0x23,
	AL_SPOPEN     = 0x2E,
	AL_UNKNOWN    = 0xFF
};

#define FAT_RO   1
#define FAT_HID  2
#define FAT_SYS  4
#define FAT_VOL  8
#define FAT_DIR 16
#define FAT_ARC 32
#define FAT_DEV 64

static char basepath[1024] = {};
static int baselen = 0;

struct dir_item_t
{
	dirent64 de;
	struct stat64 st; // "struct": <sys/stat.h> also declares a stat64() function
};

struct lock
{
	uint16_t token;
	std::vector<dir_item_t> dir_items;
};

static std::map<short, lock> locks;
static short next_key = 0;

static short get_key()
{
	short key;

	do
	{
		next_key++;
		if (!next_key) next_key++;
		key = next_key;

	} while (locks.find(key) != locks.end());

	return key;
}

static short get_lock(const uint16_t token)
{
	for (const auto &pair : locks)
	{
		if (pair.second.token == token)
		{
			dbg_print("! token %u has lock: %d\n", token, pair.first);
			return pair.first;
		}
	}
	return 0;
}

static short add_lock(const uint16_t token)
{
	short key = get_lock(token);
	if (key)
	{
		locks[key].dir_items.clear();
	}
	else
	{
		key = get_key();
		locks[key] = { token, {} };
		dbg_print("+ add lock: %d, %u\n", key, token);
	}
	return key;
}

static std::map<short, fileTYPE> open_file_handles;
static short next_fp = 1;

static short get_fp()
{
	short fp;

	do
	{
		next_fp++;
		if (!next_fp) next_fp++;
		fp = next_fp;

	} while (open_file_handles.find(fp) != open_file_handles.end());

	return fp;
}

// ---------------------------------------------------------------------------
// DOS view of the shared folder.
//
// DOS only knows 8.3 names. A host name that already is a valid 8.3 name keeps
// it (DOS shows it in upper case). Any other name gets a Windows 95 style
// alias: up to 6 characters, "~N", and up to 3 characters of extension, for
// example "Quake 1.06 shareware.zip" -> QUAKE1~1.ZIP. Accented Latin letters
// lose their accent, other characters DOS cannot show become '_'. Aliases are
// given in the sorted order of the host names, after every real 8.3 name. A file
// then keeps its alias until the PC is reset. Each DOS name found in a request
// path is turned back into the host name it stands for. Unix hidden names
// (starting with a dot) stay hidden, as before.
// ---------------------------------------------------------------------------

struct dos_entry
{
	std::string real;   // host name
	char fcb[11];       // DOS name, FCB style ("QUAKE1~1ZIP")
	struct stat64 st;   // filled when asked for
};

static bool dos_char_ok(unsigned char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
		(c && strchr("$%'-_@~`!(){}^#&", c));
}

// FCB form of a host name that already is a valid DOS name, else false.
static bool fits83(const char *name, char *fcb)
{
	size_t len = strlen(name);
	const char *dot = strrchr(name, '.');
	size_t blen = dot ? (size_t)(dot - name) : len;
	size_t elen = dot ? len - blen - 1 : 0;
	if (!blen || blen > 8 || elen > 3 || (dot && !elen)) return false;
	for (const char *c = name; *c; c++)
	{
		if (c != dot && !dos_char_ok(*c)) return false;
	}

	memset(fcb, ' ', 11);
	for (size_t i = 0; i < blen; i++) fcb[i] = toupper((unsigned char)name[i]);
	for (size_t i = 0; i < elen; i++) fcb[8 + i] = toupper((unsigned char)dot[1 + i]);
	return true;
}

// Next character of a UTF-8 host name as it goes into an alias: letters and
// digits in upper case, accented Latin letters without their accent, '_' for
// any other character DOS cannot show. Spaces and dots are dropped (0).
static char alias_char(const unsigned char *&p)
{
	unsigned c = *p++;
	if (c < 0x80)
	{
		if (c == ' ' || c == '.') return 0;
		return dos_char_ok(c) ? toupper(c) : '_';
	}

	unsigned cp;
	int more;
	if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; more = 1; }
	else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; more = 2; }
	else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; more = 3; }
	else return '_';
	while (more-- > 0 && (*p & 0xC0) == 0x80) cp = (cp << 6) | (*p++ & 0x3F);

	// U+00C0..U+00FF
	static const char latin1[] = "AAAAAAACEEEEIIIIDNOOOOO_OUUUUYTSAAAAAAACEEEEIIIIDNOOOOO_OUUUUYTY";
	if (cp >= 0xC0 && cp <= 0xFF) return latin1[cp - 0xC0];
	if (cp == 0x152 || cp == 0x153) return 'O'; // OE ligature
	return '_';
}

// Windows 95 style alias for a host name that is not a valid 8.3 name.
// next_num remembers, for each alias start, the first number not tried yet.
static void make_alias(const char *name, std::set<std::string> &taken, std::map<std::string, unsigned> &next_num, char *fcb)
{
	const char *dot = strrchr(name, '.');
	std::string base, ext;
	for (const unsigned char *p = (const unsigned char *)name; *p && (const char *)p != dot; )
	{
		char c = alias_char(p);
		if (c) base += c;
	}
	if (dot)
	{
		for (const unsigned char *p = (const unsigned char *)dot + 1; *p && ext.size() < 3; )
		{
			char c = alias_char(p);
			if (c) ext += c;
		}
	}
	if (base.empty()) base = "_";

	// the names tried below only depend on the first 6 characters and the extension
	unsigned &first = next_num[base.substr(0, 6) + "." + ext];
	for (unsigned n = first ? first : 1; n < 1000000; n++)
	{
		char tail[16];
		int tl = sprintf(tail, "~%u", n);
		std::string key = base.substr(0, 8 - tl) + tail;
		key.resize(8, ' ');
		key += ext;
		key.resize(11, ' ');
		if (taken.insert(key).second)
		{
			first = n + 1;
			memcpy(fcb, key.data(), 11);
			return;
		}
	}
	memset(fcb, '_', 11);
}

// The aliases in use: for each folder, host name -> DOS name. Programs make a list
// first, then delete or move its files one after the other. If the numbers moved
// up each time, the second one would be another file.
struct alias_list
{
	std::map<std::string, std::string> names;
	uint32_t used;
};

#define MAX_ALIAS_LISTS 256
static std::map<std::string, alias_list> alias_lists; // by folder path, in upper case
static uint32_t alias_clock = 0;

// The host folder as DOS sees it (see above). False if it cannot be read.
static bool dos_view(const char *dir, std::vector<dos_entry> &out, bool with_stat)
{
	out.clear();
	std::string full = getFullPath(dir);
	DIR *d = opendir(full.c_str());
	if (!d) return false;

	std::vector<std::string> names;
	while (struct dirent64 *de = readdir64(d))
	{
		if (de->d_name[0] != '.') names.push_back(de->d_name);
	}
	closedir(d);
	std::sort(names.begin(), names.end());

	std::set<std::string> taken;
	std::vector<bool> named(names.size(), false);
	out.resize(names.size());
	for (size_t i = 0; i < names.size(); i++)
	{
		out[i].real = names[i];
		if (fits83(names[i].c_str(), out[i].fcb) && taken.insert(std::string(out[i].fcb, 11)).second) named[i] = true;
	}

	std::string key = dir;
	for (char &c : key) c = toupper((unsigned char)c);
	alias_list &aliases = alias_lists[key];
	std::map<std::string, std::string> before;
	before.swap(aliases.names);
	aliases.used = ++alias_clock;
	for (size_t i = 0; i < names.size(); i++)
	{
		if (named[i]) continue;
		auto a = before.find(names[i]);
		if (a == before.end() || !taken.insert(a->second).second) continue;
		memcpy(out[i].fcb, a->second.data(), 11);
		aliases.names.insert(*a);
		named[i] = true;
	}

	std::map<std::string, unsigned> next_num;
	for (size_t i = 0; i < names.size(); i++)
	{
		if (!named[i])
		{
			make_alias(names[i].c_str(), taken, next_num, out[i].fcb);
			aliases.names[names[i]] = std::string(out[i].fcb, 11);
		}
		if (with_stat && stat64((full + "/" + names[i]).c_str(), &out[i].st) < 0) memset(&out[i].st, 0, sizeof(out[i].st));
	}

	if (aliases.names.empty()) alias_lists.erase(key);
	else if (alias_lists.size() > MAX_ALIAS_LISTS)
	{
		auto oldest = alias_lists.begin();
		for (auto l = alias_lists.begin(); l != alias_lists.end(); ++l) if (l->second.used < oldest->second.used) oldest = l;
		alias_lists.erase(oldest);
	}
	return true;
}

// FCB form of a name sent by DOS ("ABC.TXT" -> "ABC     TXT"); false if not 8.3.
static bool dos_fcb(const char *name, size_t len, char *fcb)
{
	memset(fcb, ' ', 11);
	if ((len == 1 || len == 2) && !strncmp(name, "..", len))
	{
		memcpy(fcb, name, len);
		return true;
	}

	size_t i = 0, n = 0;
	for (; i < len && name[i] != '.'; i++)
	{
		if (n >= 8) return false;
		fcb[n++] = toupper((unsigned char)name[i]);
	}
	if (i < len)
	{
		for (i++, n = 8; i < len; i++)
		{
			if (n >= 11 || name[i] == '.') return false;
			fcb[n++] = toupper((unsigned char)name[i]);
		}
	}
	return n > 0;
}

// FCB form of the last name of a DOS path, as DOS asked for it.
static void dos_last_fcb(const char *dospath, char *fcb)
{
	const char *s = strrchr(dospath, '\\');
	s = s ? s + 1 : dospath;
	if (!dos_fcb(s, strlen(s), fcb))
	{
		memset(fcb, ' ', 11);
		memcpy(fcb, s, std::min<size_t>(strlen(s), 8));
	}
}

// DOS wildcard match of an FCB style name against a search pattern
// ("????????.???", "*.TXT", "A?C*.*").
static bool fcb_match(const char *fcb, const char *flt)
{
	char pat[11];
	if (!strcmp(flt, ".") || !strcmp(flt, ".."))
	{
		dos_fcb(flt, strlen(flt), pat);
		return !memcmp(pat, fcb, 11);
	}

	memset(pat, ' ', 11);
	const char *p = flt;
	int n = 0;
	for (; *p && *p != '.'; p++)
	{
		if (*p == '*') while (n < 8) pat[n++] = '?';
		else if (n < 8) pat[n++] = toupper((unsigned char)*p);
	}
	if (*p == '.')
	{
		for (p++, n = 8; *p; p++)
		{
			if (*p == '*') while (n < 11) pat[n++] = '?';
			else if (n < 11) pat[n++] = toupper((unsigned char)*p);
		}
	}

	for (int i = 0; i < 11; i++)
	{
		if (pat[i] != '?' && pat[i] != fcb[i]) return false;
	}
	return true;
}

// Turns every DOS name of a normalized path (basepath/...) into the host name
// it stands for: the same name in another case, or the long name behind an
// alias. Names that do not exist yet and wildcard patterns stay as they are,
// and so does the last name when resolve_last is false (search patterns).
// A name holding a '~' is always looked up among the aliases first. A FAT file
// system also keeps short names of its own, with other numbers: false if only
// such a name fits, as it belongs to another file.
static bool resolve_dos_names(char *str, size_t size, bool resolve_last)
{
	std::string out(str, baselen);
	const char *p = str + baselen;
	while (*p == '/')
	{
		const char *s = p + 1;
		const char *e = strchr(s, '/');
		if (!e) e = s + strlen(s);
		std::string name(s, e - s);
		p = e;
		if (name.empty()) continue;

		std::string next = out + "/" + name;
		if ((!*p && !resolve_last) || strpbrk(name.c_str(), "?*") ||
			(!strchr(name.c_str(), '~') && getPathStat(next.c_str())))
		{
			out = next;
			continue;
		}

		char fcb[11];
		std::vector<dos_entry> view;
		bool found = false;
		if (dos_fcb(name.data(), name.size(), fcb) && dos_view(out.c_str(), view, false))
		{
			for (const auto &v : view)
			{
				if (!memcmp(v.fcb, fcb, 11))
				{
					next = out + "/" + v.real;
					found = true;
					break;
				}
			}
		}
		if (!found && getPathStat(next.c_str())) return false;
		out = next;
	}

	if (out.size() >= size) return false;
	strcpy(str, out.c_str());
	return true;
}

static char* find_path(const char *name, bool resolve_last = true)
{
	dbg_print("find_path(%s)\n", name);

	static char str[1024] = {};
	const char* p = strchr(name, ':');
	if (p)
	{
		name = p + 1;
	}

	strcpy(str, basepath);
	if (strlen(name))
	{
		strcat(str, "/");
		strcat(str, name);
	}

	char *bsl;
	while ((bsl = strchr(str, '\\'))) *bsl = '/';

	dbg_print("Requested path: %s\n", str);

	if (strncmp(basepath, str, baselen))
	{
		dbg_print("Not belonging to shared folder\n");
		str[0] = 0;
	}
	else if (str[baselen] && str[baselen] != '/')
	{
		dbg_print("No / after root\n");
		str[0] = 0;
	}
	else if (str[baselen])
	{
		char *cur = str + baselen;
		while (*cur)
		{
			cur++;
			char *next = strchr(cur, '/');
			if (!next) next = cur + strlen(cur);
			int len = next - cur;

			if (!len && !*next) break;

			if (!len || !strncmp(cur, ".", len))
			{
				// drop the name (memmove: the two strings overlap)
				if (*next) memmove(cur, next + 1, strlen(next + 1) + 1);
				else *cur = 0;
				cur--;
				continue;
			}

			if (!strncmp(cur, "..", len))
			{
				cur -= 2;
				while (*cur != '/') cur--;

				if (cur < str + baselen)
				{
					printf("Going above root\n");
					str[0] = 0;
					break;
				}

				// collapse the component
				memmove(cur, next, strlen(next) + 1);
				continue;
			}

			cur = next;
		}
	}

	// remove trailing /
	int len = strlen(str);
	if (len && str[len - 1] == '/') str[len - 1] = 0;

	// DOS names (8.3, aliases) -> host names
	if (str[0] && !resolve_dos_names(str, sizeof(str), resolve_last)) str[0] = 0;

	dbg_print("Converted path: %s\n", str);

	if (str[0])
	{
		char *p = strrchr(str, '/');
		if (!p) str[0] = 0;
		else
		{
			*p = 0;
			if (!PathIsDir(str, 0)) str[0] = 0;
			else *p = '/';
		}
	}

	dbg_print("returned path: %s\n", str);
	return str;
}

static void __attribute__((noinline)) memcpyb(void *dst, const void *src, int len)
{
	char *d = (char*)dst;
	char *s = (char*)src;
	while (len--) *d++ = *s++;
}


// | 7 | 6 | 5 | 4 | 3 | 2 | 1 | 0 | Directory Attribute Flags
//   |   |   |   |   |   |   |   \-- 1 = read only
//   |   |   |   |   |   |   \--- 1 = hidden
//   |   |   |   |   |   \---- 1 = system
//   |   |   |   |   \----- 1 = volume label(exclusive)
//   |   |   |   \------ 1 = subdirectory
//   |   |   \------- 1 = archive
//   \---+-------unused

static uint32_t get_attr(char *path, uint16_t *time, uint16_t *date, uint32_t *size)
{
	if (time) *time = 0;
	if (date) *date = 0;
	if (size) *size = 0;

	struct stat64 *st = getPathStat(path);
	if (!st) return 0;

	tm *t = localtime(&st->st_mtime);
	if (time) *time = (t->tm_sec / 2) | (t->tm_min << 5) | (t->tm_hour << 11);
	if (date) *date = t->tm_mday | ((t->tm_mon + 1) << 5) | ((t->tm_year - 80) << 9);
	if (size) *size = st->st_size;
	return st->st_mode;
}

// DOS opens a program it is about to run with access mode 3. That is reading: as
// it is, the mode would come back to the DOS driver, which then refuses to read.
static int access_mode(uint16_t dos_mode)
{
	const int mode = dos_mode & 3;
	return (mode == 3) ? O_RDONLY : mode;
}

static int process_request(void *reqres_buffer)
{
	static char str[1024];
	int len = *(unsigned short*)reqres_buffer;
	char func = ((char*)reqres_buffer)[4];

	dbg_hexdump(reqres_buffer, 8, 0);
	if(func != AL_WRITE) dbg_hexdump((char*)reqres_buffer+8, len, 8);

	short res = -1;
	short reslen = 0;

	unsigned short idx = 0;
	short key = 0;

	if (!baselen)
	{
		if (strlen(cfg.shared_folder))
		{
			if (cfg.shared_folder[0] == '/') strcpy(basepath, cfg.shared_folder);
			else
			{
				strcpy(basepath, HomeDir());
				strcat(basepath, "/");
				strcat(basepath, cfg.shared_folder);
			}
		}
		else
		{
			strcpy(basepath, HomeDir());
			strcat(basepath, "/shared");
		}

		baselen = strlen(basepath);
		if (baselen && basepath[baselen - 1] == '/')
		{
			basepath[baselen - 1] = 0;
			baselen--;
		}

		if (baselen) FileCreatePath(basepath);
	}

	char *buf = ((char*)reqres_buffer) + 8;
	len = std::min(len, MAX_DATA);
	buf[len] = 0;

	switch (func)
	{
	case AL_RMDIR:
	{
		dbg_print("> AL_RMDIR\n");

		char *path = find_path(buf);
		if (!*path)
		{
			res = 3;
			break;
		}

		if(!DirDelete(path))
		{
			dbg_print("Cannot delete dir %s\n", path);
			res = 29;
			break;
		}

		res = 0;
	}
	break;

	case AL_MKDIR:
	{
		dbg_print("> AL_MKDIR\n");

		char *path = find_path(buf);
		if (!*path)
		{
			res = 3;
			break;
		}

		if (FileExists(path, 0) || PathIsDir(path, 0))
		{
			res = 5;
			break;
		}

		if (!FileCreatePath(path))
		{
			res = 29;
			break;
		}

		res = 0;
	}
	break;

	case AL_CHDIR:
	{
		dbg_print("> AL_CHDIR\n");

		char *path = find_path(buf);
		if (!*path || !PathIsDir(path))
		{
			res = 3;
			break;
		}

		res = 0;
	}
	break;

	case AL_OPEN:
	{
		dbg_print("> AL_OPEN\n");

		uint16_t attr = *(uint16_t *)buf;
		char dosname[11]; // the name DOS asked for: an alias stays an alias
		dos_last_fcb(buf + 6, dosname);
		char *path = find_path(buf + 6);
		if (!*path)
		{
			res = 3;
			break;
		}

		if (!FileExists(path, 0))
		{
			res = 2;
			break;
		}

		int mode = access_mode(attr);

		short key = get_fp();
		open_file_handles[key] = {};

		if (!FileOpenEx(&open_file_handles[key], path, mode, 0, 0))
		{
			open_file_handles.erase(key);
			res = 5;
			break;
		}

		dbg_print("opened handle: %d\n", key);

		*buf++ = 0;
		memcpy(buf, dosname, 11);
		buf += 11;
		get_attr(path, (uint16_t*)buf, (uint16_t*)(buf + 2), (uint32_t*)(buf + 4));
		buf += 8;
		*buf++ = key;
		*buf++ = key >> 8;
		*buf++ = 0;
		*buf++ = 0;
		*buf++ = mode;

		/*
	   Bit 0-2 access mode
		   000=read
		   001=write
		   010=read/write
	   4-6 sharing mode
		   000=compatibility
		   001=deny read/write
		   010=deny write
		   011=deny read
		   100=deny none
		13 critical error handling
		   0=execute INT 24
		   1=return error code
		14 buffering
		   0=buffer writes
		   1=don't buffer writes
		15 1=FCB SFT
		*/
		reslen = 25;
		res = 0;
	}
	break;

	case AL_CREATE:
	{
		dbg_print("> AL_CREATE\n");

		const bool must_be_new = buf[1]; // INT 21h function 5Bh
		char dosname[11]; // the name DOS asked for: an alias stays an alias
		dos_last_fcb(buf + 6, dosname);
		char *path = find_path(buf + 6);
		if (!*path)
		{
			res = 3;
			break;
		}

		if (must_be_new && FileExists(path, 0))
		{
			res = 0x50;
			break;
		}

		int mode = O_RDWR | O_CREAT | O_TRUNC;

		short key = get_fp();
		open_file_handles[key] = {};

		if (!FileOpenEx(&open_file_handles[key], path, mode, 0, 0))
		{
			open_file_handles.erase(key);
			res = 5;
			break;
		}

		dbg_print("opened handle: %d\n", key);

		*buf++ = 0;
		memcpy(buf, dosname, 11);
		buf += 11;
		get_attr(path, (uint16_t*)buf, (uint16_t*)(buf + 2), (uint32_t*)(buf + 4));
		buf += 8;
		*buf++ = key;
		*buf++ = key >> 8;
		*buf++ = 0;
		*buf++ = 0;
		*buf++ = 2;

		reslen = 25;
		res = 0;
	}
	break;

	case AL_SPOPEN:
	{
		dbg_print("> AL_SPOPEN\n");

		/* actioncode contains instructions about how to behave...
		 *   high nibble = action if file does NOT exist:
		 *     0000 fail
		 *     0001 create
		 *   low nibble = action if file DOES exist
		 *     0000 fail
		 *     0001 open
		 *     0010 truncate/open */
		uint16_t attr = *(uint16_t *)buf;
		uint16_t actioncode = *(uint16_t *)(buf + 2);
		uint16_t openmode = *(uint16_t *)(buf + 4);

		char dosname[11]; // the name DOS asked for: an alias stays an alias
		dos_last_fcb(buf + 6, dosname);
		char *path = find_path(buf + 6);
		if (!*path)
		{
			res = 3;
			break;
		}

		int mode = access_mode(openmode);
		const uint8_t reply_mode = (openmode & 0x7c) | mode;
		uint16_t spopres = 0;

		if (FileExists(path, 0))
		{
			if ((actioncode & 0xF) == 1)
			{
				spopres = 1;
			}
			else if ((actioncode & 0xF) == 2)
			{
				mode = O_RDWR | O_TRUNC;
				spopres = 3;
			}
			else
			{
				res = 5;
				break;
			}
		}
		else
		{
			// some copiers create an empty file with hidden attribute and then fail if found non-hidden file
			// so prohibit to create a hidden file.
			if ((actioncode & 0xF0) == 0x10 && !(attr & FAT_HID))
			{
				mode = O_RDWR | O_CREAT;
				spopres = 2;
			}
			else
			{
				res = 2;
				break;
			}
		}

		key = get_fp();
		open_file_handles[key] = {};

		if (!FileOpenEx(&open_file_handles[key], path, mode, 0, 0))
		{
			open_file_handles.erase(key);
			res = 5;
			break;
		}

		dbg_print("opened handle: %d\n", key);

		*buf++ = 0;
		memcpy(buf, dosname, 11);
		buf += 11;
		get_attr(path, (uint16_t*)buf, (uint16_t*)(buf + 2), (uint32_t*)(buf + 4)); // 12 14 16
		buf += 8;
		*buf++ = key;
		*buf++ = key >> 8;
		*buf++ = spopres;
		*buf++ = spopres >> 8;
		*buf++ = reply_mode;

		reslen = 25;
		res = 0;
	}
	break;

	case AL_CLOSE:
	{
		dbg_print("> AL_CLOSE\n");

		key = *(short *)buf;
		if (open_file_handles.find(key) != open_file_handles.end())
		{
			FileClose(&open_file_handles[key]);
			open_file_handles.erase(key);

			dbg_print("closed handle: %d\n", key);
		}

		reslen = 0;
		res = 0;
	}
	break;

	case AL_READ:
	{
		dbg_print("> AL_READ\n");

		key = buf[4] | (buf[5] << 8);
		if (open_file_handles.find(key) == open_file_handles.end())
		{
			res = 5;
			break;
		}

		uint32_t off;
		memcpyb(&off, buf, 4);
		uint16_t sz = std::min<int>(*(uint16_t*)(buf + 6), MAX_DATA); // the mailbox ends there
		dbg_print("  read %d bytes at %d\n", sz, off);

		FileSeek(&open_file_handles[key], off, SEEK_SET);

		int read = FileReadAdv(&open_file_handles[key], buf, sz, -1);
		if (read < 0)
		{
			res = 5;
			break;
		}

		dbg_print("  was read %d\n", read);

		reslen = read;
		res = 0;
	}
	break;

	case AL_WRITE:
	{
		dbg_print("> AL_WRITE\n");

		key = buf[4] | (buf[5] << 8);
		if (open_file_handles.find(key) == open_file_handles.end())
		{
			res = 5;
			break;
		}

		uint32_t off;
		memcpyb(&off, buf, 4);
		uint16_t sz = std::min<int>(*(uint16_t*)(buf + 6), MAX_DATA - 8);
		dbg_print("  write %d bytes at %d\n", sz, off);

		FileSeek(&open_file_handles[key], off, SEEK_SET);

		int written = 0;
		if (sz)
		{
			written = FileWriteAdv(&open_file_handles[key], buf + 8, sz);
			if (!written)
			{
				res = 5;
				break;
			}
		}

		dbg_print("  written %d\n", written);

		*buf++ = written;
		*buf++ = written >> 8;

		reslen = 2;
		res = 0;
	}
	break;

	case AL_LOCK:
	{
		dbg_print("> AL_LOCK\n");

		reslen = 0;
		res = 0;
	}
	break;

	case AL_DISKSPACE:
	{
		dbg_print("> AL_DISKSPACE\n");
		uint32_t total = 10;
		uint32_t avail = 1;

		// Set the sector size to the maximum size supported by FAT16:
		//   1024 MB - 2047 MB: 64 Sectors/Cluster, 32K Cluster Size
		//
		// This allows for MS-DOS version that only support up to 64
		// Sectors/Cluster to display a non-zero value for disk space remaning.
		uint32_t spc = 64;	// Sectors/Cluster (normally based on partition size)
		uint32_t bps = 512;	// Bytes/Sector (this value is not adjusted)

		struct statvfs st;
		if (!statvfs(getFullPath(basepath), &st))
		{
			// Calculate the size available and remaining as reported from Linux
			uint64_t sz = st.f_bsize * st.f_blocks;
			uint64_t av = st.f_bsize * st.f_bavail;
			// Convert those values into cluster sizes.
			total = sz / (bps * spc);
			avail = av / (bps * spc);
		}

		// Limit the total and available sizes to the maximum supported size
		// based on the cluster size. (In our case 2GB at 32KB clusters)
		if (total > UINT16_MAX) total = UINT16_MAX;
		if (avail > UINT16_MAX) avail = UINT16_MAX;

		*buf++ = total;
		*buf++ = total >> 8;
		*buf++ = bps;
		*buf++ = bps >> 8;
		*buf++ = avail;
		*buf++ = avail >> 8;

		reslen = 6;
		res = spc;
	}
	break;

	case AL_SETATTR:
	{
		dbg_print("> AL_SETATTR\n");
		reslen = 0;
		res = 0;
	}
	break;

	case AL_GETATTR:
	{
		dbg_print("> AL_GETATTR\n");

		char *path = find_path(buf);
		if (!*path)
		{
			res = 2;
			break;
		}

		uint16_t time, date;
		uint32_t sz;
		uint32_t mode = get_attr(path, &time, &date, &sz);

		if (!mode)
		{
			res = 2;
			break;
		}

		*buf++ = time;
		*buf++ = time >> 8;
		*buf++ = date;
		*buf++ = date >> 8;
		*buf++ = sz;
		*buf++ = sz >> 8;
		*buf++ = sz >> 16;
		*buf++ = sz >> 24;
		*buf++ = (mode & S_IFDIR) ? FAT_DIR : 0;
		*buf++ = 0;

		res = 0;
		reslen = 10;
	}
	break;

	case AL_RENAME:
	{
		dbg_print("> AL_RENAME\n");

		int srclen = (*buf++) & 0xFF;
		char *path = find_path(buf + srclen);
		if (!*path)
		{
			res = 3;
			break;
		}
		strcpy(str, getFullPath(path));

		buf[srclen] = 0;
		path = find_path(buf);
		if (!*path)
		{
			res = 2;
			break;
		}

		// DOS never renames over another file (rename() would silently replace it)
		struct stat64 src_st, dst_st;
		if (!stat64(str, &dst_st) &&
			(stat64(getFullPath(path), &src_st) || src_st.st_dev != dst_st.st_dev || src_st.st_ino != dst_st.st_ino))
		{
			res = 5;
			break;
		}

		if (rename(getFullPath(path), str))
		{
			res = 5;
			break;
		}

		res = 0;
	}
	break;

	case AL_DELETE:
	{
		dbg_print("> AL_DELETE\n");

		char *path = find_path(buf);
		if (!*path)
		{
			res = 3;
			break;
		}

		if(!strpbrk(path, "?*"))
		{
			res = FileDelete(path) ? 0 : 2;
			break;
		}

		char *flt = strrchr(path, '/');
		if (!flt)
		{
			res = 0x12;
			break;
		}
		*flt++ = 0;

		// match the pattern against the names DOS sees (8.3 names and aliases)
		std::vector<dos_entry> view;
		if (!dos_view(path, view, true))
		{
			res = 2;
			break;
		}

		const std::string full_path = getFullPath(path);
		int found  = 0;
		res = 0;
		for (const auto &v : view)
		{
			if (!S_ISREG(v.st.st_mode) || !fcb_match(v.fcb, flt))
			{
				dbg_print("skipped %s\n", v.real.c_str());
				continue;
			}

			std::string tmp = full_path + "/" + v.real;
			dbg_print("AL_DELETE: %s\n", tmp.c_str());
			if (unlink(tmp.c_str()) == -1)
			{
				res = 2;
				continue;
			}
			found = 1;
		}
		if (!found) res = 2;
		break;
	}
	break;

	case AL_FINDFIRST:
	{
		dbg_print("> AL_FINDFIRST\n");

		const uint16_t token = ((uint16_t *)buf)[0];

		char attr = buf[2];

		char *path = find_path(buf+3, false); // the last name is the search pattern
		if (!*path)
		{
			res = 3;
			break;
		}

		char *flt = strrchr(path, '/');
		if (!flt)
		{
			res = 0x12;
			break;
		}

		*flt++ = 0;
		key = add_lock(token);

		std::vector<dos_entry> view;
		if (!dos_view(path, view, true))
		{
			locks.erase(key);
			printf("Couldn't open dir: %s\n", getFullPath(path));
			res = 3;
			break;
		}

		if (attr == 8)
		{
			struct dirent64 de = {};
			strcpy(de.d_name, "MiSTer");
			locks[key].dir_items.push_back({ de, {} });

			*buf++ = 8;
			memcpyb(buf, "MiSTer     ", 11);

			buf += 11;
			*buf++ = 0; *buf++ = 0; // time;
			*buf++ = 0; *buf++ = 0; // date;
			*buf++ = 0; *buf++ = 0; *buf++ = 0; *buf++ = 0; // size;
			*buf++ = key;
			*buf++ = key >> 8;
			*buf++ = 0; *buf++ = 0;

			res = 0;
			reslen = 24;
			break;
		}
		else
		{
			// "." and ".." exist in subfolders only, as on a FAT disk
			if ((attr & FAT_DIR) && path[baselen])
			{
				for (const char *dots : { ".", ".." })
				{
					char fcb[11];
					dos_fcb(dots, strlen(dots), fcb);
					struct stat64 *st = getPathStat((std::string(path) + "/" + dots).c_str());
					if (st && fcb_match(fcb, flt))
					{
						dir_item_t item = {};
						memcpy(item.de.d_name, fcb, 11);
						item.de.d_type = DT_DIR;
						item.st = *st;
						locks[key].dir_items.push_back(item);
					}
				}
			}

			for (const auto &v : view)
			{
				const bool isdir = S_ISDIR(v.st.st_mode);
				if (!(S_ISREG(v.st.st_mode) || (isdir && (attr & FAT_DIR))) || !fcb_match(v.fcb, flt)) continue;

				dir_item_t item = {};
				memcpy(item.de.d_name, v.fcb, 11);
				item.de.d_type = isdir ? DT_DIR : DT_REG;
				item.st = v.st;
				locks[key].dir_items.push_back(item);
			}
		}
	}
	// fall through

	case AL_FINDNEXT:
	{
		if (func == AL_FINDNEXT)
		{
			dbg_print("> AL_FINDNEXT\n");

			key = *(short *)buf;
			idx = *(short *)(buf+2);
			idx++;

			if (locks.find(key) == locks.end())
			{
				dbg_print("Key %d not found\n", key);
				res = 0x12;
				break;
			}
		}

		if (idx >= locks[key].dir_items.size())
		{
			if (locks.find(key) != locks.end()) locks.erase(key);

			dbg_print("No more items\n");
			res = 0x12;
			break;
		}

		*buf++ = (locks[key].dir_items[idx].de.d_type == DT_DIR) ? FAT_DIR : 0;
		memcpyb(buf, locks[key].dir_items[idx].de.d_name, 11);
		buf += 11;

		tm *t = localtime(&locks[key].dir_items[idx].st.st_mtime);
		uint16_t time = (t->tm_sec / 2) | (t->tm_min << 5) | (t->tm_hour << 11);
		uint16_t date = t->tm_mday | ((t->tm_mon + 1) << 5) | ((t->tm_year - 80) << 9);

		*buf++ = time;
		*buf++ = time >> 8;
		*buf++ = date;
		*buf++ = date >> 8;

		memcpyb(buf, &locks[key].dir_items[idx].st.st_size, 4);
		buf += 4;
		*buf++ = key;
		*buf++ = key >> 8;
		*buf++ = idx;
		*buf++ = idx >> 8;

		res = 0;
		reslen = 24;
	}
	break;

	case AL_SKFMEND:
	{
		dbg_print("> AL_SKFMEND\n");

		key = buf[4] | (buf[5] << 8);
		if (open_file_handles.find(key) == open_file_handles.end())
		{
			res = 2;
			break;
		}

		int32_t off;
		memcpyb(&off, buf, 4);

		int32_t sz = open_file_handles[key].size;
		off += sz;
		if (off < 0) off = 0;

		memcpyb(buf, &off, 4);

		res = 0;
		reslen = 4;
	}
	break;

	case AL_QUALIFY:
	{
		dbg_print("> AL_QUALIFY\n");

		res = 0;
		reslen = 128;
	}
	break;

	}

	((short *)reqres_buffer)[0] = reslen;
	((short *)reqres_buffer)[2] = res;
	dbg_print("result %d, %d:\n", reslen, res);
	dbg_hexdump(reqres_buffer, 8, 0);
	if (reslen > 0 && func != AL_READ)
	{
		dbg_hexdump((char*)reqres_buffer + 8, reslen, 8);
	}
	return reslen;
}

// The mailbox is not ordinary memory: it only takes aligned accesses, any other one ends
// the program (SIGBUS). The compiler and the C library make such accesses freely, so a
// request is worked out on a copy. The copy is aligned like the mailbox and whole words
// are copied, which keeps memcpy() on aligned accesses.
static uint8_t request[SHMEM_SIZE] __attribute__((aligned(64)));

static void copy_words(void *dst, const void *src, int len)
{
	memcpy(dst, src, (len + 3) & ~3);
}

void x86_share_poll()
{
	if (!shmem)
	{
		shmem = (uint8_t *)shmem_map(SHMEM_ADDR, SHMEM_SIZE);
		if (!shmem) shmem = (uint8_t *)-1;
	}
	else if (shmem != (uint8_t *)-1)
	{
		static uint32_t old_req_id = 0;
		uint32_t req_id = *(uint32_t*)(shmem + REQUEST_FLG);

		if ((uint16_t)old_req_id != (uint16_t)req_id)
		{
			dbg_print("\nnew req: %08X\n", req_id);
			old_req_id = req_id;

			if (((req_id >> 16) & 0xFFFF) == 0xA55A && ((req_id + 77) & 0xFF) == ((req_id >> 8) & 0xFF))
			{
				uint8_t *mailbox = shmem + REQUEST_BUFFER;
				uint8_t *copy = request + REQUEST_BUFFER;
				copy_words(copy, mailbox, HDRLEN);
				copy_words(copy + HDRLEN, mailbox + HDRLEN, std::min<int>(*(uint16_t*)copy, MAX_DATA));

				copy_words(mailbox, copy, HDRLEN + process_request(copy));
				*(uint16_t*)(shmem + REQUEST_FLG + 2) = (uint16_t)req_id;
			}
		}
	}
}

void x86_share_reset()
{
	open_file_handles.clear();
	locks.clear();
	alias_lists.clear();
	next_fp = 1;
	next_key = 1;
}
