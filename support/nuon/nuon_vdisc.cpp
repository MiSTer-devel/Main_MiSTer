#include <algorithm>
#include <ctype.h>
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <memory>
#include <string>
#include <vector>

#include "../../file_io.h"
#include "../../lib/md5/md5.h"
#include "nuon_vdisc.h"

namespace {

static const uint32_t SECTOR_SZ         = 2048;
static const uint32_t DVD_ECC_SECTORS   = 16;
static const uint16_t NUON_COFF_MAGIC   = 0x0120;
static const uint32_t COFF_HDR_SZ       = 20;
static const uint32_t COFF_SCN_SZ       = 44;
static const uint32_t BLES_HDR_LEN      = 0x70;
static const uint32_t BLES_BLOCK_LEN    = 0x470;
static const uint32_t UDF_MAX_SHORT_AD  = 0x3FFFF800U;
static const size_t   MAX_VDISC_ENTRIES = 512;

static inline uint32_t align_up(uint32_t v, uint32_t m) { return ((v + m - 1) / m) * m; }
static inline uint32_t sectors_for(uint64_t n) { return n ? (uint32_t)((n + SECTOR_SZ - 1) / SECTOR_SZ) : 0; }

static inline uint16_t rd_be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline uint32_t rd_be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static inline void wr_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void wr_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void wr_le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static inline void wr_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static inline void wr_le64(uint8_t *p, uint64_t v) { wr_le32(p, (uint32_t)v); wr_le32(p + 4, (uint32_t)(v >> 32)); }
static inline void wr_both16(uint8_t *p, uint16_t v) { wr_le16(p, v); wr_be16(p + 2, v); }
static inline void wr_both32(uint8_t *p, uint32_t v) { wr_le32(p, v); wr_be32(p + 4, v); }

static uint16_t crc_itu16(const uint8_t *data, size_t len)
{
	uint16_t crc = 0;
	for (size_t i = 0; i < len; i++)
	{
		crc ^= (uint16_t)((uint16_t)data[i] << 8);
		for (int b = 0; b < 8; b++)
			crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
	}
	return crc;
}

static std::string clean_iso_token(const std::string &s, size_t max_len = 0)
{
	std::string out;
	for (unsigned char c : s)
	{
		char u = (char)toupper(c);
		out.push_back(((u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '_') ? u : '_');
	}
	if (out.empty()) out = "_";
	if (max_len && out.size() > max_len) out.resize(max_len);
	return out;
}

static std::string sanitize_vol_id(const std::string &raw)
{
	std::string t = clean_iso_token(raw);
	size_t a = t.find_first_not_of('_');
	if (a == std::string::npos) return "NUON_DISC";
	size_t b = t.find_last_not_of('_');
	t = t.substr(a, b - a + 1);
	if (t.size() > 30) t.resize(30);
	return t.empty() ? "NUON_DISC" : t;
}

struct MetaSector
{
	uint32_t lba;
	uint8_t  data[SECTOR_SZ];
};

struct FileExtent
{
	uint32_t             start_lba;
	uint32_t             sectors;
	uint64_t             total_size;
	std::vector<uint8_t> prefix;
	std::string          host_path;
	uint64_t             host_size;
};

struct VDiscState
{
	bool                    active = false;
	bool                    is_dvd = false;
	uint32_t                total_sectors = 0;
	std::vector<MetaSector> meta;
	std::vector<FileExtent> extents;
	fileTYPE                cached_f;
	std::string             cached_path;
};

static VDiscState g_vd;

static void put_meta_sector(uint32_t lba, const uint8_t sec[SECTOR_SZ])
{
	bool nz = false;
	for (uint32_t i = 0; i < SECTOR_SZ; i++) { if (sec[i]) { nz = true; break; } }
	if (!nz) return;
	for (auto &m : g_vd.meta)
	{
		if (m.lba == lba) { memcpy(m.data, sec, SECTOR_SZ); return; }
	}
	MetaSector ms;
	ms.lba = lba;
	memcpy(ms.data, sec, SECTOR_SZ);
	g_vd.meta.push_back(ms);
}

static void put_meta_range(uint32_t start_lba, const uint8_t *buf, size_t len)
{
	uint32_t n = (uint32_t)(len / SECTOR_SZ);
	for (uint32_t i = 0; i < n; i++) put_meta_sector(start_lba + i, buf + i * SECTOR_SZ);
}

struct VNode
{
	std::string                       name;
	bool                              is_dir = false;
	std::vector<uint8_t>              prefix;
	std::string                       host_path;
	uint64_t                          host_size = 0;
	uint64_t                          size = 0;
	std::vector<std::unique_ptr<VNode>> children;

	std::string                       iso_ident;
	std::string                       iso_stem;
	std::string                       iso_ext;
	uint32_t                          iso_dir_lba = 0;
	uint32_t                          iso_dir_size = 0;
	uint16_t                          iso_dir_num = 0;
	uint16_t                          iso_parent_num = 1;

	uint32_t                          data_lba = 0;
	uint64_t                          udf_uid = 0;
	uint32_t                          udf_fe_blk = 0;
	uint32_t                          udf_fid_blk = 0;
	std::vector<uint8_t>              udf_fids;
};

static VNode *ensure_child_dir(VNode *cur, const std::string &name)
{
	for (auto &c : cur->children)
	{
		if (!strcasecmp(c->name.c_str(), name.c_str()))
			return c->is_dir ? c.get() : nullptr;
	}
	std::unique_ptr<VNode> d(new VNode());
	d->name = name;
	d->is_dir = true;
	VNode *ptr = d.get();
	cur->children.push_back(std::move(d));
	return ptr;
}

static bool add_tree_file(VNode *dir, const std::string &name, const std::string &host_path, uint64_t host_size, const std::vector<uint8_t> &prefix)
{
	if (prefix.size() + host_size >= 0xFFFFFFFFULL) return false;
	for (auto &c : dir->children)
	{
		if (!strcasecmp(c->name.c_str(), name.c_str())) return false;
	}
	std::unique_ptr<VNode> f(new VNode());
	f->name = name;
	f->is_dir = false;
	f->prefix = prefix;
	f->host_path = host_path;
	f->host_size = host_size;
	f->size = prefix.size() + host_size;
	dir->children.push_back(std::move(f));
	return true;
}

static void assign_iso_idents(VNode *dir)
{
	std::vector<VNode *> order;
	for (auto &c : dir->children) order.push_back(c.get());
	std::sort(order.begin(), order.end(), [](const VNode *a, const VNode *b) {
		return strcasecmp(a->name.c_str(), b->name.c_str()) < 0;
	});

	std::vector<std::string> used;
	auto is_used = [&](const std::string &id) {
		return std::find(used.begin(), used.end(), id) != used.end();
	};

	for (VNode *c : order)
	{
		if (c->is_dir)
		{
			std::string base = clean_iso_token(c->name, 8);
			std::string cand = base;
			for (int idx = 1; is_used(cand); idx++)
			{
				char suf[16];
				snprintf(suf, sizeof(suf), "_%d", idx);
				size_t sl = strlen(suf);
				size_t keep = (sl < 8) ? (8 - sl) : 1;
				cand = base.substr(0, std::min(base.size(), keep)) + suf;
			}
			used.push_back(cand);
			c->iso_ident = cand;
			c->iso_stem = cand;
			c->iso_ext.clear();
			assign_iso_idents(c);
		}
		else
		{
			size_t dot = c->name.rfind('.');
			std::string b_clean, e_clean;
			if (dot != std::string::npos && dot > 0)
			{
				b_clean = clean_iso_token(c->name.substr(0, dot), 8);
				e_clean = clean_iso_token(c->name.substr(dot + 1), 3);
			}
			else
			{
				b_clean = clean_iso_token(c->name, 8);
			}
			std::string stem = b_clean;
			std::string cand = e_clean.empty() ? (stem + ";1") : (stem + "." + e_clean + ";1");
			for (int idx = 1; is_used(cand); idx++)
			{
				char suf[16];
				snprintf(suf, sizeof(suf), "_%d", idx);
				size_t sl = strlen(suf);
				size_t keep = (sl < 8) ? (8 - sl) : 1;
				stem = b_clean.substr(0, std::min(b_clean.size(), keep)) + suf;
				cand = e_clean.empty() ? (stem + ";1") : (stem + "." + e_clean + ";1");
			}
			used.push_back(cand);
			c->iso_ident = cand;
			c->iso_stem = stem;
			c->iso_ext = e_clean;
		}
	}
}

static std::vector<VNode *> sorted_iso_children(VNode *dir)
{
	std::vector<VNode *> items;
	size_t max_b = 0, max_e = 0;
	for (auto &c : dir->children)
	{
		items.push_back(c.get());
		if (c->iso_stem.size() > max_b) max_b = c->iso_stem.size();
		if (c->iso_ext.size() > max_e) max_e = c->iso_ext.size();
	}
	std::sort(items.begin(), items.end(), [=](const VNode *a, const VNode *b) {
		std::string ab = a->iso_stem + std::string(max_b - a->iso_stem.size(), ' ');
		std::string bb = b->iso_stem + std::string(max_b - b->iso_stem.size(), ' ');
		if (ab != bb) return ab < bb;
		std::string ae = a->iso_ext + std::string(max_e - a->iso_ext.size(), ' ');
		std::string be = b->iso_ext + std::string(max_e - b->iso_ext.size(), ' ');
		return ae < be;
	});
	return items;
}

static inline uint32_t iso_rec_len(size_t ident_len)
{
	return (uint32_t)(33 + ident_len + ((ident_len & 1) ? 0 : 1));
}

static void write_iso_dir_rec(uint8_t *dst, const uint8_t *ident, size_t ident_len, uint32_t lba, uint32_t len, bool is_dir)
{
	uint32_t rlen = iso_rec_len(ident_len);
	memset(dst, 0, rlen);
	dst[0] = (uint8_t)rlen;
	wr_both32(dst + 2, lba);
	wr_both32(dst + 10, len);
	dst[18] = 101; // 2001 - 1900
	dst[19] = 7;
	dst[20] = 31;
	dst[25] = is_dir ? 0x02 : 0x00;
	wr_both16(dst + 28, 1);
	dst[32] = (uint8_t)ident_len;
	memcpy(dst + 33, ident, ident_len);
}

static uint32_t calc_iso_dir_size(VNode *dir)
{
	uint32_t sectors = 1;
	uint32_t used = 2 * iso_rec_len(1);
	for (VNode *c : sorted_iso_children(dir))
	{
		uint32_t rl = iso_rec_len(c->iso_ident.size());
		if (used + rl > SECTOR_SZ) { sectors++; used = 0; }
		used += rl;
	}
	return sectors * SECTOR_SZ;
}

static void collect_iso_bfs(VNode *root, std::vector<VNode *> &dirs, std::vector<VNode *> &parents)
{
	dirs.push_back(root);
	parents.push_back(root);
	root->iso_dir_num = 1;
	root->iso_parent_num = 1;
	for (size_t i = 0; i < dirs.size(); i++)
	{
		VNode *cur = dirs[i];
		for (VNode *c : sorted_iso_children(cur))
		{
			if (c->is_dir)
			{
				c->iso_dir_num = (uint16_t)(dirs.size() + 1);
				c->iso_parent_num = cur->iso_dir_num;
				dirs.push_back(c);
				parents.push_back(cur);
			}
		}
	}
}

static uint32_t build_iso_path_tables(const std::vector<VNode *> &dirs, std::vector<uint8_t> &pt_l, std::vector<uint8_t> &pt_m)
{
	pt_l.clear();
	pt_m.clear();
	for (VNode *d : dirs)
	{
		const uint8_t zero_id = 0;
		const uint8_t *id_ptr = (d->iso_dir_num == 1) ? &zero_id : (const uint8_t *)d->iso_ident.data();
		size_t id_len = (d->iso_dir_num == 1) ? 1 : d->iso_ident.size();
		size_t rec_len = 8 + id_len + (id_len & 1);
		size_t off = pt_l.size();
		pt_l.resize(off + rec_len, 0);
		pt_m.resize(off + rec_len, 0);

		pt_l[off + 0] = pt_m[off + 0] = (uint8_t)id_len;
		wr_le32(&pt_l[off + 2], d->iso_dir_lba);
		wr_be32(&pt_m[off + 2], d->iso_dir_lba);
		wr_le16(&pt_l[off + 6], d->iso_parent_num);
		wr_be16(&pt_m[off + 6], d->iso_parent_num);
		memcpy(&pt_l[off + 8], id_ptr, id_len);
		memcpy(&pt_m[off + 8], id_ptr, id_len);
	}
	uint32_t raw_sz = (uint32_t)pt_l.size();
	uint32_t padded = align_up(raw_sz ? raw_sz : 1, SECTOR_SZ);
	pt_l.resize(padded, 0);
	pt_m.resize(padded, 0);
	return raw_sz;
}

static std::vector<uint8_t> build_iso_dir_bytes(VNode *dir, VNode *parent)
{
	std::vector<uint8_t> buf(dir->iso_dir_size, 0);
	uint8_t self_id = 0, par_id = 1;
	uint32_t pos = 0;
	write_iso_dir_rec(&buf[pos], &self_id, 1, dir->iso_dir_lba, dir->iso_dir_size, true);
	pos += iso_rec_len(1);
	write_iso_dir_rec(&buf[pos], &par_id, 1, parent->iso_dir_lba, parent->iso_dir_size, true);
	pos += iso_rec_len(1);

	for (VNode *c : sorted_iso_children(dir))
	{
		uint32_t rl = iso_rec_len(c->iso_ident.size());
		if ((pos % SECTOR_SZ) + rl > SECTOR_SZ) pos = ((pos / SECTOR_SZ) + 1) * SECTOR_SZ;
		uint32_t elba = c->is_dir ? c->iso_dir_lba : c->data_lba;
		uint32_t elen = c->is_dir ? c->iso_dir_size : (uint32_t)c->size;
		write_iso_dir_rec(&buf[pos], (const uint8_t *)c->iso_ident.data(), c->iso_ident.size(), elba, elen, c->is_dir);
		pos += rl;
	}
	return buf;
}

static void build_iso_pvd(uint8_t pvd[SECTOR_SZ], const std::string &vol_id, uint32_t total_sectors, uint32_t pt_raw_sz, uint32_t pt_l_lba, uint32_t pt_m_lba, VNode *root)
{
	memset(pvd, 0, SECTOR_SZ);
	memcpy(pvd, "\x01" "CD001\x01", 7);
	memset(pvd + 8, ' ', 64);
	memcpy(pvd + 8, "NUON", 4);
	memcpy(pvd + 40, vol_id.data(), std::min<size_t>(vol_id.size(), 32));
	wr_both32(pvd + 80, total_sectors);
	wr_both16(pvd + 120, 1);
	wr_both16(pvd + 124, 1);
	wr_both16(pvd + 128, SECTOR_SZ);
	wr_both32(pvd + 132, pt_raw_sz);
	wr_le32(pvd + 140, pt_l_lba);
	wr_be32(pvd + 148, pt_m_lba);
	uint8_t root_id = 0;
	write_iso_dir_rec(pvd + 156, &root_id, 1, root->iso_dir_lba, root->iso_dir_size, true);
	memset(pvd + 190, ' ', 813 - 190);
	memcpy(pvd + 574, "MISTER_NUON", 11);
	memcpy(pvd + 813, "2001073100000000\x00", 17);
	memcpy(pvd + 830, "2001073100000000\x00", 17);
	memcpy(pvd + 847, "0000000000000000\x00", 17);
	memcpy(pvd + 864, "0000000000000000\x00", 17);
	pvd[881] = 1;
}

static void udf_charspec(uint8_t dst[64])
{
	memset(dst, 0, 64);
	memcpy(dst + 1, "OSTA Compressed Unicode", 23);
}

static void udf_dstring(uint8_t *dst, size_t field_len, const std::string &s)
{
	memset(dst, 0, field_len);
	if (s.empty() || field_len < 2) return;
	size_t n = std::min(s.size(), field_len - 2);
	dst[0] = 0x08;
	memcpy(dst + 1, s.data(), n);
	dst[field_len - 1] = (uint8_t)(1 + n);
}

static void udf_timestamp(uint8_t dst[12])
{
	memset(dst, 0, 12);
	wr_le16(dst + 0, 0x1000);
	wr_le16(dst + 2, 2001);
	dst[4] = 7;
	dst[5] = 31;
}

static void udf_regid(uint8_t dst[32], const char *ident, const uint8_t *suffix8 = nullptr)
{
	memset(dst, 0, 32);
	size_t n = std::min<size_t>(strlen(ident), 23);
	memcpy(dst + 1, ident, n);
	if (suffix8) memcpy(dst + 24, suffix8, 8);
}

static void udf_domain_id(uint8_t dst[32])
{
	uint8_t suf[8] = { 0x02, 0x01, 0x03, 0, 0, 0, 0, 0 };
	udf_regid(dst, "*OSTA UDF Compliant", suf);
}

static void udf_finalize_tag(uint8_t *buf, uint16_t tag_id, uint32_t tag_loc, uint16_t crc_len)
{
	uint16_t crc = crc_itu16(buf + 16, crc_len);
	wr_le16(buf + 0, tag_id);
	wr_le16(buf + 2, 2);
	buf[4] = 0;
	buf[5] = 0;
	wr_le16(buf + 6, 0);
	wr_le16(buf + 8, crc);
	wr_le16(buf + 10, crc_len);
	wr_le32(buf + 12, tag_loc);
	uint8_t csum = 0;
	for (int i = 0; i < 16; i++) if (i != 4) csum = (uint8_t)(csum + buf[i]);
	buf[4] = csum;
}

static void put_udf_vds(uint32_t vds_lba, const std::string &vol_id, uint32_t part_start, uint32_t part_len, uint32_t lvid_lba)
{
	uint8_t cset[64], impl_id[32], dom_id[32], lv_id[32], ts[12], sec[SECTOR_SZ];
	udf_charspec(cset);
	udf_regid(impl_id, "*nuon_mister");
	udf_domain_id(dom_id);
	uint8_t lv_suf[8] = { 0x02, 0x01, 0, 0, 0, 0, 0, 0 };
	udf_regid(lv_id, "*UDF LV Info", lv_suf);
	udf_timestamp(ts);

	// 0: PVD (Tag 1)
	memset(sec, 0, SECTOR_SZ);
	udf_dstring(sec + 24, 32, vol_id);
	wr_le16(sec + 56, 1); wr_le16(sec + 58, 1); wr_le16(sec + 60, 2); wr_le16(sec + 62, 2);
	wr_le32(sec + 64, 1); wr_le32(sec + 68, 1);
	udf_dstring(sec + 72, 128, "3A9F2C01_" + vol_id);
	memcpy(sec + 200, cset, 64);
	memcpy(sec + 264, cset, 64);
	memcpy(sec + 376, ts, 12);
	memcpy(sec + 388, impl_id, 32);
	udf_finalize_tag(sec, 1, vds_lba + 0, 496);
	put_meta_sector(vds_lba + 0, sec);

	// 1: IUVD (Tag 4)
	memset(sec, 0, SECTOR_SZ);
	wr_le32(sec + 16, 1);
	memcpy(sec + 20, lv_id, 32);
	memcpy(sec + 52, cset, 64);
	udf_dstring(sec + 116, 128, vol_id);
	udf_dstring(sec + 244, 36, "NUON_MiSTer");
	udf_dstring(sec + 280, 36, "Main_MiSTer");
	udf_dstring(sec + 316, 36, "UDF 1.02 Bridge");
	memcpy(sec + 352, impl_id, 32);
	udf_finalize_tag(sec, 4, vds_lba + 1, 496);
	put_meta_sector(vds_lba + 1, sec);

	// 2: PD (Tag 5)
	memset(sec, 0, SECTOR_SZ);
	wr_le32(sec + 16, 2); wr_le16(sec + 20, 1); wr_le16(sec + 22, 0);
	udf_regid(sec + 24, "+NSR02");
	wr_le32(sec + 184, 1); wr_le32(sec + 188, part_start); wr_le32(sec + 192, part_len);
	memcpy(sec + 196, impl_id, 32);
	udf_finalize_tag(sec, 5, vds_lba + 2, 496);
	put_meta_sector(vds_lba + 2, sec);

	// 3: LVD (Tag 6)
	memset(sec, 0, SECTOR_SZ);
	wr_le32(sec + 16, 3);
	memcpy(sec + 20, cset, 64);
	udf_dstring(sec + 84, 128, vol_id);
	wr_le32(sec + 212, SECTOR_SZ);
	memcpy(sec + 216, dom_id, 32);
	wr_le32(sec + 248, 2 * SECTOR_SZ);
	wr_le32(sec + 264, 6); wr_le32(sec + 268, 1);
	memcpy(sec + 272, impl_id, 32);
	wr_le32(sec + 432, 2 * SECTOR_SZ); wr_le32(sec + 436, lvid_lba);
	sec[440] = 1; sec[441] = 6; wr_le16(sec + 442, 1); wr_le16(sec + 444, 0);
	udf_finalize_tag(sec, 6, vds_lba + 3, 446 - 16);
	put_meta_sector(vds_lba + 3, sec);

	// 4: USD (Tag 7)
	memset(sec, 0, SECTOR_SZ);
	wr_le32(sec + 16, 4);
	udf_finalize_tag(sec, 7, vds_lba + 4, 8);
	put_meta_sector(vds_lba + 4, sec);

	// 5: TD (Tag 8)
	memset(sec, 0, SECTOR_SZ);
	udf_finalize_tag(sec, 8, vds_lba + 5, 496);
	put_meta_sector(vds_lba + 5, sec);
}

static void put_udf_avdp(uint32_t avdp_lba, uint32_t main_vds_lba, uint32_t res_vds_lba)
{
	uint8_t sec[SECTOR_SZ] = {};
	wr_le32(sec + 16, 16 * SECTOR_SZ);
	wr_le32(sec + 20, main_vds_lba);
	wr_le32(sec + 24, 16 * SECTOR_SZ);
	wr_le32(sec + 28, res_vds_lba);
	udf_finalize_tag(sec, 2, avdp_lba, 496);
	put_meta_sector(avdp_lba, sec);
}

static void build_udf_fe(uint8_t fe[SECTOR_SZ], uint32_t fe_blk, bool is_dir, uint16_t link_cnt, uint64_t info_len, uint32_t data_blk, uint64_t uid)
{
	memset(fe, 0, SECTOR_SZ);
	wr_le16(fe + 20, 4);
	wr_le16(fe + 24, 1);
	fe[27] = is_dir ? 4 : 5;
	wr_le16(fe + 34, 0x0020);
	wr_le32(fe + 36, 0xFFFFFFFFU);
	wr_le32(fe + 40, 0xFFFFFFFFU);
	wr_le32(fe + 44, 0x7CA5U);
	wr_le16(fe + 48, link_cnt);
	wr_le64(fe + 56, info_len);
	wr_le64(fe + 64, sectors_for(info_len));
	uint8_t ts[12];
	udf_timestamp(ts);
	memcpy(fe + 72, ts, 12);
	memcpy(fe + 84, ts, 12);
	memcpy(fe + 96, ts, 12);
	wr_le32(fe + 108, 1);
	udf_regid(fe + 128, "*nuon_mister");

	uint32_t ads_len = 0;
	uint64_t rem = info_len;
	uint32_t cur_blk = data_blk;
	while (rem > 0)
	{
		uint32_t chunk = (rem > UDF_MAX_SHORT_AD) ? UDF_MAX_SHORT_AD : (uint32_t)rem;
		wr_le32(fe + 176 + ads_len, chunk);
		wr_le32(fe + 176 + ads_len + 4, cur_blk);
		ads_len += 8;
		cur_blk += sectors_for(chunk);
		rem -= chunk;
	}
	wr_le64(fe + 160, uid);
	wr_le32(fe + 172, ads_len);
	udf_finalize_tag(fe, 261, fe_blk, (uint16_t)(160 + ads_len));
}

static void append_udf_fid(std::vector<uint8_t> &stream, uint32_t fid_start_blk, uint8_t chars, uint32_t target_fe_blk, uint64_t target_uid, const std::string &name)
{
	uint32_t tag_blk = fid_start_blk + (uint32_t)(stream.size() / SECTOR_SZ);
	uint8_t l_fi = name.empty() ? 0 : (uint8_t)std::min<size_t>(1 + name.size(), 255);
	uint32_t tot = align_up(38U + l_fi, 4);
	size_t base = stream.size();
	stream.resize(base + tot, 0);
	uint8_t *fid = &stream[base];

	wr_le16(fid + 16, 1);
	fid[18] = chars;
	fid[19] = l_fi;
	wr_le32(fid + 20, SECTOR_SZ);
	wr_le32(fid + 24, target_fe_blk);
	wr_le32(fid + 30, (uint32_t)target_uid);
	if (l_fi)
	{
		fid[38] = 0x08;
		memcpy(fid + 39, name.data(), l_fi - 1);
	}
	udf_finalize_tag(fid, 257, tag_blk, (uint16_t)(tot - 16));
}

static void finalize_vdisc()
{
	std::sort(g_vd.meta.begin(), g_vd.meta.end(), [](const MetaSector &a, const MetaSector &b) {
		return a.lba < b.lba;
	});
	std::sort(g_vd.extents.begin(), g_vd.extents.end(), [](const FileExtent &a, const FileExtent &b) {
		return a.start_lba < b.start_lba;
	});
	g_vd.active = true;
}

static bool scan_cd_folder(const std::string &dir_full, const std::string &dir_rel, VNode *dir_node, size_t &entry_count)
{
	DIR *d = opendir(dir_full.c_str());
	if (!d) return false;

	std::vector<std::string> names;
	while (struct dirent *de = readdir(d))
	{
		if (de->d_name[0] == '.') continue;
		names.push_back(de->d_name);
	}
	closedir(d);

	std::sort(names.begin(), names.end(), [](const std::string &a, const std::string &b) {
		return strcasecmp(a.c_str(), b.c_str()) < 0;
	});

	for (const std::string &nm : names)
	{
		if (entry_count >= MAX_VDISC_ENTRIES) break;
		std::string full = dir_full + "/" + nm;
		std::string rel = dir_rel.empty() ? nm : (dir_rel + "/" + nm);
		struct stat st = {};
		if (stat(full.c_str(), &st) != 0) continue;
		if (S_ISDIR(st.st_mode))
		{
			VNode *sub = ensure_child_dir(dir_node, nm);
			if (!sub) return false;
			entry_count++;
			if (!scan_cd_folder(full, rel, sub, entry_count)) return false;
		}
		else if (S_ISREG(st.st_mode))
		{
			if (!add_tree_file(dir_node, nm, rel, (uint64_t)st.st_size, {})) return false;
			entry_count++;
		}
	}
	return true;
}

static bool compute_coff_bles(fileTYPE *f, uint8_t bles_out[BLES_BLOCK_LEN])
{
	uint64_t coff_sz = (uint64_t)f->size;
	if (coff_sz < COFF_HDR_SZ || coff_sz + BLES_BLOCK_LEN >= 0xFFFFFFFFULL) return false;

	uint8_t fh[COFF_HDR_SZ];
	if (!FileSeek(f, 0, SEEK_SET) || FileReadAdv(f, fh, COFF_HDR_SZ) != (int)COFF_HDR_SZ) return false;
	if (!memcmp(fh, "Bles", 4)) return false;

	uint16_t magic = rd_be16(fh + 0);
	uint16_t nscns = rd_be16(fh + 2);
	uint16_t opthdr = rd_be16(fh + 16);
	if (magic != NUON_COFF_MAGIC || nscns == 0 || nscns > 512) return false;

	uint32_t hdrs_end = COFF_HDR_SZ + (uint32_t)opthdr + (uint32_t)nscns * COFF_SCN_SZ;
	if (coff_sz < hdrs_end) return false;

	std::vector<uint8_t> hdrs(hdrs_end);
	if (!FileSeek(f, 0, SEEK_SET) || FileReadAdv(f, hdrs.data(), (int)hdrs_end) != (int)hdrs_end) return false;

	MD5Context md5;
	MD5Init(&md5);
	MD5Update(&md5, hdrs.data(), hdrs_end);

	int loaded = 0;
	uint8_t chunk[4096];
	for (uint16_t idx = 0; idx < nscns; idx++)
	{
		const uint8_t *sh = hdrs.data() + COFF_HDR_SZ + opthdr + (uint32_t)idx * COFF_SCN_SZ;
		uint32_t s_size = rd_be32(sh + 16);
		uint32_t s_scnptr = rd_be32(sh + 20);
		uint32_t s_flags = rd_be32(sh + 40);
		if (!(s_flags & 0x60U)) continue;
		if ((uint64_t)s_scnptr + (uint64_t)s_size > coff_sz) return false;
		if (s_size > 0)
		{
			if (!FileSeek(f, (__off64_t)s_scnptr, SEEK_SET)) return false;
			uint32_t rem = s_size;
			while (rem > 0)
			{
				uint32_t n = std::min<uint32_t>(rem, sizeof(chunk));
				if (FileReadAdv(f, chunk, (int)n) != (int)n) return false;
				MD5Update(&md5, chunk, n);
				rem -= n;
			}
		}
		loaded++;
	}
	if (!loaded) return false;

	uint8_t digest[16];
	MD5Final(digest, &md5);

	memset(bles_out, 0, BLES_BLOCK_LEN);
	memcpy(bles_out, "Bles", 4);
	wr_be16(bles_out + 0x04, 1);
	bles_out[0x06] = 0;
	memcpy(bles_out + 0x40, digest, 16);
	wr_be32(bles_out + 0x50, BLES_BLOCK_LEN);
	wr_be32(bles_out + 0x5C, BLES_HDR_LEN);
	return true;
}

} // namespace

void nuon_vdisc_unmount()
{
	if (g_vd.cached_f.opened()) FileClose(&g_vd.cached_f);
	g_vd.cached_path.clear();
	g_vd.meta.clear();
	g_vd.extents.clear();
	g_vd.active = false;
	g_vd.is_dvd = false;
	g_vd.total_sectors = 0;
}

int nuon_vdisc_active() { return g_vd.active ? 1 : 0; }
int nuon_vdisc_is_dvd() { return (g_vd.active && g_vd.is_dvd) ? 1 : 0; }
uint32_t nuon_vdisc_sectors() { return g_vd.active ? g_vd.total_sectors : 0; }

int nuon_vdisc_mount_cd(const char *filename)
{
	nuon_vdisc_unmount();

	fileTYPE f;
	if (!FileOpen(&f, filename)) return 0;
	uint8_t magic[12] = {};
	int rd = FileReadAdv(&f, magic, 12);
	uint64_t fsz = (uint64_t)f.size;
	FileClose(&f);
	if (rd != 12 || memcmp(magic, "NUONROM-DISK", 12) != 0) return 0;

	std::string path_str(filename);
	size_t slash = path_str.rfind('/');
	std::string base = (slash == std::string::npos) ? path_str : path_str.substr(slash + 1);
	std::string dir_rel = (slash == std::string::npos) ? "" : path_str.substr(0, slash);

	VNode root;
	root.is_dir = true;
	std::string vol_src;

	if (!strcasecmp(base.c_str(), "NUON.CD") && !dir_rel.empty())
	{
		std::string dir_full(getFullPath(dir_rel.c_str()));
		size_t dslash = dir_rel.rfind('/');
		vol_src = (dslash == std::string::npos) ? dir_rel : dir_rel.substr(dslash + 1);
		size_t cnt = 0;
		if (!scan_cd_folder(dir_full, dir_rel, &root, cnt)) return 0;
	}
	else
	{
		size_t dot = base.rfind('.');
		vol_src = (dot == std::string::npos) ? base : base.substr(0, dot);
		if (!add_tree_file(&root, "NUON.CD", path_str, fsz, {})) return 0;
	}

	std::string vol_id = sanitize_vol_id(vol_src);
	assign_iso_idents(&root);
	std::vector<VNode *> iso_dirs, iso_parents;
	collect_iso_bfs(&root, iso_dirs, iso_parents);

	std::vector<uint8_t> pt_l, pt_m;
	uint32_t pt_raw_sz = build_iso_path_tables(iso_dirs, pt_l, pt_m);
	uint32_t pt_sects = (uint32_t)(pt_l.size() / SECTOR_SZ);

	uint32_t type_l_lba = 18;
	uint32_t type_m_lba = 18 + pt_sects;
	uint32_t cur_lba = 18 + 2 * pt_sects;

	for (VNode *d : iso_dirs)
	{
		d->iso_dir_size = calc_iso_dir_size(d);
		d->iso_dir_lba = cur_lba;
		cur_lba += d->iso_dir_size / SECTOR_SZ;
	}

	for (VNode *d : iso_dirs)
	{
		for (VNode *c : sorted_iso_children(d))
		{
			if (!c->is_dir)
			{
				c->data_lba = cur_lba;
				uint32_t nsec = sectors_for(c->size);
				if (nsec > 0)
				{
					FileExtent ext;
					ext.start_lba = cur_lba;
					ext.sectors = nsec;
					ext.total_size = c->size;
					ext.prefix = c->prefix;
					ext.host_path = c->host_path;
					ext.host_size = c->host_size;
					g_vd.extents.push_back(std::move(ext));
				}
				cur_lba += nsec;
			}
		}
	}

	uint32_t total_sectors = std::max<uint32_t>(cur_lba, 300U);
	build_iso_path_tables(iso_dirs, pt_l, pt_m);

	uint8_t sec[SECTOR_SZ];
	build_iso_pvd(sec, vol_id, total_sectors, pt_raw_sz, type_l_lba, type_m_lba, &root);
	put_meta_sector(16, sec);

	memset(sec, 0, SECTOR_SZ);
	memcpy(sec, "\xFF" "CD001\x01", 7);
	put_meta_sector(17, sec);

	put_meta_range(type_l_lba, pt_l.data(), pt_l.size());
	put_meta_range(type_m_lba, pt_m.data(), pt_m.size());

	for (size_t i = 0; i < iso_dirs.size(); i++)
	{
		std::vector<uint8_t> db = build_iso_dir_bytes(iso_dirs[i], iso_parents[i]);
		put_meta_range(iso_dirs[i]->iso_dir_lba, db.data(), db.size());
	}

	g_vd.is_dvd = false;
	g_vd.total_sectors = total_sectors;
	finalize_vdisc();
	return 1;
}

int nuon_vdisc_mount_cof(const char *filename)
{
	nuon_vdisc_unmount();

	fileTYPE f;
	if (!FileOpen(&f, filename)) return 0;
	uint8_t bles[BLES_BLOCK_LEN];
	bool ok = compute_coff_bles(&f, bles);
	uint64_t coff_sz = (uint64_t)f.size;
	FileClose(&f);
	if (!ok) return 0;

	std::string path_str(filename);
	size_t slash = path_str.rfind('/');
	std::string base = (slash == std::string::npos) ? path_str : path_str.substr(slash + 1);
	size_t dot = base.rfind('.');
	std::string vol_id = sanitize_vol_id((dot == std::string::npos) ? base : base.substr(0, dot));

	VNode root;
	root.is_dir = true;
	VNode *nuon_dir = ensure_child_dir(&root, "NUON");
	std::vector<uint8_t> prefix(bles, bles + BLES_BLOCK_LEN);
	if (!nuon_dir || !add_tree_file(nuon_dir, "nuon.run", path_str, coff_sz, prefix)) return 0;
	VNode *run_node = nuon_dir->children[0].get();

	assign_iso_idents(&root);
	std::vector<VNode *> iso_dirs, iso_parents;
	collect_iso_bfs(&root, iso_dirs, iso_parents);

	std::vector<uint8_t> pt_l, pt_m;
	uint32_t pt_raw_sz = build_iso_path_tables(iso_dirs, pt_l, pt_m);
	uint32_t pt_sects = (uint32_t)(pt_l.size() / SECTOR_SZ);

	const uint32_t main_vds_lba = 32;
	const uint32_t lvid_lba     = 48;
	const uint32_t avdp1_lba    = 256;
	const uint32_t type_l_lba   = 257;
	const uint32_t type_m_lba   = type_l_lba + pt_sects;
	uint32_t cur_lba            = type_m_lba + pt_sects;

	for (VNode *d : iso_dirs)
	{
		d->iso_dir_size = calc_iso_dir_size(d);
		d->iso_dir_lba = cur_lba;
		cur_lba += d->iso_dir_size / SECTOR_SZ;
	}

	uint32_t part_start = align_up(cur_lba, DVD_ECC_SECTORS);

	// Partition 0 layout: 0=FSD, 1=TD, 2=root FE, 3=root FIDs, 4=NUON FE, 5=NUON FIDs, 6=nuon.run FE, 16..=data
	root.udf_uid = 0;       root.udf_fe_blk = 2;     root.udf_fid_blk = 3;
	nuon_dir->udf_uid = 16; nuon_dir->udf_fe_blk = 4; nuon_dir->udf_fid_blk = 5;
	run_node->udf_uid = 17; run_node->udf_fe_blk = 6;

	uint32_t data_part_blk = DVD_ECC_SECTORS;
	run_node->data_lba = part_start + data_part_blk;
	uint32_t run_sects = sectors_for(run_node->size);
	uint32_t part_len = align_up(std::max<uint32_t>(data_part_blk + run_sects, 16U), DVD_ECC_SECTORS);
	uint32_t res_vds_lba = part_start + part_len;
	uint32_t total_sectors = res_vds_lba + 32;
	uint32_t avdp2_lba = total_sectors - 1;

	FileExtent ext;
	ext.start_lba = run_node->data_lba;
	ext.sectors = run_sects;
	ext.total_size = run_node->size;
	ext.prefix = run_node->prefix;
	ext.host_path = run_node->host_path;
	ext.host_size = run_node->host_size;
	g_vd.extents.push_back(std::move(ext));

	build_iso_path_tables(iso_dirs, pt_l, pt_m);

	uint8_t sec[SECTOR_SZ];
	build_iso_pvd(sec, vol_id, total_sectors, pt_raw_sz, type_l_lba, type_m_lba, &root);
	put_meta_sector(16, sec);

	memset(sec, 0, SECTOR_SZ); memcpy(sec, "\xFF" "CD001\x01", 7); put_meta_sector(17, sec);
	memset(sec, 0, SECTOR_SZ); memcpy(sec, "\x00" "BEA01\x01", 7); put_meta_sector(18, sec);
	memset(sec, 0, SECTOR_SZ); memcpy(sec, "\x00" "NSR02\x01", 7); put_meta_sector(19, sec);
	memset(sec, 0, SECTOR_SZ); memcpy(sec, "\x00" "TEA01\x01", 7); put_meta_sector(20, sec);

	put_udf_vds(main_vds_lba, vol_id, part_start, part_len, lvid_lba);

	// LVID + TD at 48..49
	memset(sec, 0, SECTOR_SZ);
	uint8_t ts[12];
	udf_timestamp(ts);
	memcpy(sec + 16, ts, 12);
	wr_le32(sec + 28, 1);
	wr_le64(sec + 40, 18); // next UniqueID
	wr_le32(sec + 72, 1); wr_le32(sec + 76, 46);
	wr_le32(sec + 80, 0); wr_le32(sec + 84, part_len);
	udf_regid(sec + 88, "*nuon_mister");
	wr_le32(sec + 120, 1); wr_le32(sec + 124, 2);
	wr_le16(sec + 128, 0x0102); wr_le16(sec + 130, 0x0102); wr_le16(sec + 132, 0x0102);
	udf_finalize_tag(sec, 9, lvid_lba, 134 - 16);
	put_meta_sector(lvid_lba, sec);

	memset(sec, 0, SECTOR_SZ);
	udf_finalize_tag(sec, 8, lvid_lba + 1, 496);
	put_meta_sector(lvid_lba + 1, sec);

	put_udf_avdp(avdp1_lba, main_vds_lba, res_vds_lba);

	put_meta_range(type_l_lba, pt_l.data(), pt_l.size());
	put_meta_range(type_m_lba, pt_m.data(), pt_m.size());
	for (size_t i = 0; i < iso_dirs.size(); i++)
	{
		std::vector<uint8_t> db = build_iso_dir_bytes(iso_dirs[i], iso_parents[i]);
		put_meta_range(iso_dirs[i]->iso_dir_lba, db.data(), db.size());
	}

	// Partition 0: FSD (part+0) + TD (part+1)
	uint8_t cset[64], dom_id[32];
	udf_charspec(cset);
	udf_domain_id(dom_id);
	memset(sec, 0, SECTOR_SZ);
	memcpy(sec + 16, ts, 12);
	wr_le16(sec + 28, 3); wr_le16(sec + 30, 3);
	wr_le32(sec + 32, 1); wr_le32(sec + 36, 1);
	memcpy(sec + 48, cset, 64);
	udf_dstring(sec + 112, 128, vol_id);
	memcpy(sec + 240, cset, 64);
	udf_dstring(sec + 304, 32, vol_id);
	wr_le32(sec + 400, SECTOR_SZ); wr_le32(sec + 404, root.udf_fe_blk);
	memcpy(sec + 416, dom_id, 32);
	udf_finalize_tag(sec, 256, 0, 496);
	put_meta_sector(part_start + 0, sec);

	memset(sec, 0, SECTOR_SZ);
	udf_finalize_tag(sec, 8, 1, 496);
	put_meta_sector(part_start + 1, sec);

	// Root Dir FE & FIDs
	append_udf_fid(root.udf_fids, root.udf_fid_blk, 0x0A, root.udf_fe_blk, root.udf_uid, "");
	append_udf_fid(root.udf_fids, root.udf_fid_blk, 0x02, nuon_dir->udf_fe_blk, nuon_dir->udf_uid, "NUON");
	build_udf_fe(sec, root.udf_fe_blk, true, 2, root.udf_fids.size(), root.udf_fid_blk, root.udf_uid);
	put_meta_sector(part_start + root.udf_fe_blk, sec);
	memset(sec, 0, SECTOR_SZ);
	memcpy(sec, root.udf_fids.data(), root.udf_fids.size());
	put_meta_sector(part_start + root.udf_fid_blk, sec);

	// /NUON Dir FE & FIDs
	append_udf_fid(nuon_dir->udf_fids, nuon_dir->udf_fid_blk, 0x0A, root.udf_fe_blk, root.udf_uid, "");
	append_udf_fid(nuon_dir->udf_fids, nuon_dir->udf_fid_blk, 0x00, run_node->udf_fe_blk, run_node->udf_uid, "nuon.run");
	build_udf_fe(sec, nuon_dir->udf_fe_blk, true, 1, nuon_dir->udf_fids.size(), nuon_dir->udf_fid_blk, nuon_dir->udf_uid);
	put_meta_sector(part_start + nuon_dir->udf_fe_blk, sec);
	memset(sec, 0, SECTOR_SZ);
	memcpy(sec, nuon_dir->udf_fids.data(), nuon_dir->udf_fids.size());
	put_meta_sector(part_start + nuon_dir->udf_fid_blk, sec);

	// /NUON/nuon.run File FE
	build_udf_fe(sec, run_node->udf_fe_blk, false, 1, run_node->size, data_part_blk, run_node->udf_uid);
	put_meta_sector(part_start + run_node->udf_fe_blk, sec);

	// Reserve VDS & trailing AVDP at N-1
	put_udf_vds(res_vds_lba, vol_id, part_start, part_len, lvid_lba);
	put_udf_avdp(avdp2_lba, main_vds_lba, res_vds_lba);

	g_vd.is_dvd = true;
	g_vd.total_sectors = total_sectors;
	finalize_vdisc();
	return 1;
}

void nuon_vdisc_read_sector(uint32_t lba, uint8_t out[2048])
{
	memset(out, 0, SECTOR_SZ);
	if (!g_vd.active || lba >= g_vd.total_sectors) return;

	auto mit = std::lower_bound(g_vd.meta.begin(), g_vd.meta.end(), lba, [](const MetaSector &m, uint32_t k) {
		return m.lba < k;
	});
	if (mit != g_vd.meta.end() && mit->lba == lba)
	{
		memcpy(out, mit->data, SECTOR_SZ);
		return;
	}

	auto eit = std::upper_bound(g_vd.extents.begin(), g_vd.extents.end(), lba, [](uint32_t k, const FileExtent &e) {
		return k < e.start_lba;
	});
	if (eit == g_vd.extents.begin()) return;
	--eit;
	if (lba < eit->start_lba || lba >= eit->start_lba + eit->sectors) return;

	uint64_t rel = (uint64_t)(lba - eit->start_lba) * SECTOR_SZ;
	if (rel >= eit->total_size) return;

	uint32_t valid = (uint32_t)std::min<uint64_t>(SECTOR_SZ, eit->total_size - rel);
	uint32_t done = 0;
	uint64_t pfx_sz = eit->prefix.size();

	if (rel < pfx_sz)
	{
		uint32_t n = (uint32_t)std::min<uint64_t>(valid, pfx_sz - rel);
		memcpy(out, eit->prefix.data() + (size_t)rel, n);
		done += n;
		rel += n;
	}

	if (done < valid)
	{
		uint64_t f_off = rel - pfx_sz;
		uint32_t need = valid - done;
		if (!g_vd.cached_f.opened() || g_vd.cached_path != eit->host_path)
		{
			if (g_vd.cached_f.opened()) FileClose(&g_vd.cached_f);
			g_vd.cached_path.clear();
			if (!FileOpen(&g_vd.cached_f, eit->host_path.c_str())) return;
			g_vd.cached_path = eit->host_path;
		}
		if (FileSeek(&g_vd.cached_f, (__off64_t)f_off, SEEK_SET))
			FileReadAdv(&g_vd.cached_f, out + done, (int)need);
	}
}
