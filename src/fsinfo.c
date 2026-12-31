/*
 * Copyright (c) 2026 p4rol
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
/*
 * fsinfo.c: what filesystem a partition holds, read from its superblock:
 * FFS1, FFS2, FAT12/16/32, ext2/3/4 and NTFS. Size, free space and volume
 * label where the superblock has them, and faults that can be seen there.
 * Reads only.
 */
#include <sys/param.h>
#include <ufs/ffs/fs.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disktool.h"

#define FAT_MAXREAD	(64U * 1024 * 1024)

const char *
dt_fs_name(int kind)
{
	switch (kind) {
	case DT_FS_FFS1:	return "ffs1";
	case DT_FS_FFS2:	return "ffs2";
	case DT_FS_FAT12:	return "fat12";
	case DT_FS_FAT16:	return "fat16";
	case DT_FS_FAT32:	return "fat32";
	case DT_FS_EXT2:	return "ext2";
	case DT_FS_EXT3:	return "ext3";
	case DT_FS_EXT4:	return "ext4";
	case DT_FS_NTFS:	return "ntfs";
	default:		return "";
	}
}

/* A label from a fixed field: printable ASCII, trailing blanks dropped. */
static void
copy_label(char *dst, size_t dlen, const uint8_t *src, size_t slen)
{
	size_t n = 0, i;

	for (i = 0; i < slen && src[i] != '\0' && n + 1 < dlen; i++)
		dst[n++] = src[i] >= 0x20 && src[i] < 0x7f ? (char)src[i] : '?';
	while (n > 0 && dst[n - 1] == ' ')
		n--;
	dst[n] = '\0';
}

static int
probe_ffs(const struct dt_src *src, uint64_t start, uint64_t bytes,
    struct dt_fs *fs)
{
	/*
	 * Where the kernel looks for a superblock (SBLOCKSEARCH): FFS2 at
	 * any of them (makefs(8) puts it at 8192), FFS1 only at 8192.
	 */
	static const struct {
		uint64_t	off;
		int32_t		magic;
		int		kind;
	} where[] = {
		{ SBLOCK_UFS2, FS_UFS2_MAGIC, DT_FS_FFS2 },
		{ SBLOCK_UFS1, FS_UFS2_MAGIC, DT_FS_FFS2 },
		{ SBLOCK_UFS1, FS_UFS1_MAGIC, DT_FS_FFS1 },
		{ 262144, FS_UFS2_MAGIC, DT_FS_FFS2 },	/* SBLOCK_PIGGY */
	};
	struct fs sb;
	uint8_t *buf;
	uint64_t total, nfree, fsbytes;
	size_t i;

	if ((buf = malloc(SBLOCKSIZE)) == NULL)
		return 0;
	for (i = 0; i < sizeof(where) / sizeof(where[0]); i++) {
		if (where[i].off + SBLOCKSIZE > bytes ||
		    dt_read_bytes(src, start * src->secsize + where[i].off,
		    SBLOCKSIZE, buf) == -1)
			continue;
		memset(&sb, 0, sizeof(sb));
		memcpy(&sb, buf, sizeof(sb) < SBLOCKSIZE ? sizeof(sb) :
		    SBLOCKSIZE);
		if (sb.fs_magic != where[i].magic || sb.fs_fsize < 512 ||
		    sb.fs_frag < 1 || sb.fs_frag > 8 ||
		    sb.fs_bsize != sb.fs_fsize * sb.fs_frag)
			continue;
		fs->kind = where[i].kind;
		if (fs->kind == DT_FS_FFS2 ||
		    (sb.fs_ffs1_flags & FS_FLAGS_UPDATED)) {
			total = (uint64_t)sb.fs_dsize;
			nfree = (uint64_t)sb.fs_cstotal.cs_nbfree * sb.fs_frag +
			    (uint64_t)sb.fs_cstotal.cs_nffree;
			fsbytes = (uint64_t)sb.fs_size * sb.fs_fsize;
		} else {
			total = (uint64_t)sb.fs_ffs1_dsize;
			nfree = (uint64_t)sb.fs_ffs1_cstotal.cs_nbfree *
			    sb.fs_frag + (uint64_t)sb.fs_ffs1_cstotal.cs_nffree;
			fsbytes = (uint64_t)sb.fs_ffs1_size * sb.fs_fsize;
		}
		fs->have_space = 1;
		fs->ffs_frags = fsbytes / sb.fs_fsize;
		fs->ffs_fsize = (uint32_t)sb.fs_fsize;
		fs->ffs_fpg = sb.fs_fpg > 0 ? (uint32_t)sb.fs_fpg : 0;
		fs->ffs_dblkno = sb.fs_dblkno > 0 ? (uint32_t)sb.fs_dblkno : 0;
		fs->size = total * sb.fs_fsize;
		fs->free = nfree * sb.fs_fsize;
		if (fs->free > fs->size)
			fs->free = fs->size;
		copy_label(fs->label, sizeof(fs->label), sb.fs_volname,
		    sizeof(sb.fs_volname));
		if (fsbytes > bytes)
			snprintf(fs->problem, sizeof(fs->problem),
			    "%s", DT_FS_TOOBIG);
		else if (sb.fs_clean == 0)
			snprintf(fs->problem, sizeof(fs->problem), "not clean");
		free(buf);
		return 1;
	}
	free(buf);
	return 0;
}

static int
probe_ext2(const uint8_t *b, uint64_t bytes, struct dt_fs *fs)
{
	const uint8_t *sb = b + 1024;
	uint64_t blocks, nfree;
	uint32_t log, compat, incompat;
	uint16_t state;

	if (dt_le16(sb + 56) != 0xef53)
		return 0;
	log = dt_le32(sb + 24);
	blocks = dt_le32(sb + 4);
	nfree = dt_le32(sb + 12);
	compat = dt_le32(sb + 92);
	incompat = dt_le32(sb + 96);
	state = dt_le16(sb + 58);
	if (incompat & 0x80) {		/* 64bit */
		blocks |= (uint64_t)dt_le32(sb + 0x150) << 32;
		nfree |= (uint64_t)dt_le32(sb + 0x158) << 32;
	}
	if (incompat & 0x40)
		fs->kind = DT_FS_EXT4;
	else if (compat & 0x4)
		fs->kind = DT_FS_EXT3;
	else
		fs->kind = DT_FS_EXT2;
	fs->ext_compat = compat;
	fs->ext_incompat = incompat;
	fs->ext_rocompat = dt_le32(sb + 100);
	copy_label(fs->label, sizeof(fs->label), sb + 120, 16);
	snprintf(fs->uuid, sizeof(fs->uuid), "%02x%02x%02x%02x-%02x%02x-"
	    "%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", sb[104], sb[105],
	    sb[106], sb[107], sb[108], sb[109], sb[110], sb[111], sb[112],
	    sb[113], sb[114], sb[115], sb[116], sb[117], sb[118], sb[119]);
	if (log > 6 || blocks == 0 || nfree > blocks) {
		snprintf(fs->problem, sizeof(fs->problem),
		    "the superblock is damaged");
		return 1;
	}
	fs->have_space = 1;
	fs->size = blocks << (10 + log);
	fs->free = nfree << (10 + log);
	if (fs->size > bytes)
		snprintf(fs->problem, sizeof(fs->problem),
		    "%s", DT_FS_TOOBIG);
	else if ((state & 1) == 0)
		snprintf(fs->problem, sizeof(fs->problem), "not clean");
	return 1;
}

static int
is_pow2(uint32_t v)
{
	return v != 0 && (v & (v - 1)) == 0;
}

static uint32_t
fat_entry(const uint8_t *fat, int bits, uint64_t n)
{
	const uint8_t *p;

	switch (bits) {
	case 12:
		p = fat + n * 3 / 2;
		return n & 1 ? (uint32_t)(p[0] >> 4 | p[1] << 4) :
		    (uint32_t)(p[0] | (p[1] & 0x0f) << 8);
	case 16:
		return dt_le16(fat + n * 2);
	default:
		return dt_le32(fat + n * 4) & 0x0fffffff;
	}
}

static int
probe_fat(const struct dt_src *src, uint64_t start, const uint8_t *b,
    uint64_t bytes, struct dt_fs *fs)
{
	uint32_t bps, spc, res, nfats, rootents, fatsz, rootsecs;
	uint64_t tot, firstdata, clusters, cap, n, last, nfree;
	size_t fatbytes;
	uint8_t *fat;
	int bits;

	if (!((b[0] == 0xeb && b[2] == 0x90) || b[0] == 0xe9))
		return 0;
	bps = dt_le16(b + 11);
	spc = b[13];
	res = dt_le16(b + 14);
	nfats = b[16];
	rootents = dt_le16(b + 17);
	tot = dt_le16(b + 19) ? dt_le16(b + 19) : dt_le32(b + 32);
	fatsz = dt_le16(b + 22) ? dt_le16(b + 22) : dt_le32(b + 36);
	if (bps < 512 || bps > 4096 || !is_pow2(bps) || !is_pow2(spc) ||
	    res == 0 || nfats == 0 || nfats > 2 || tot == 0 || fatsz == 0)
		return 0;
	rootsecs = (rootents * 32 + bps - 1) / bps;
	firstdata = res + (uint64_t)nfats * fatsz + rootsecs;
	if (firstdata >= tot)
		return 0;
	clusters = (tot - firstdata) / spc;
	if (clusters < 4085) {
		fs->kind = DT_FS_FAT12;
		bits = 12;
	} else if (clusters < 65525) {
		fs->kind = DT_FS_FAT16;
		bits = 16;
	} else {
		fs->kind = DT_FS_FAT32;
		bits = 32;
	}
	/* The volume ID is the serial number of the extended boot record. */
	if (fs->kind == DT_FS_FAT32 && b[66] == 0x29) {
		copy_label(fs->label, sizeof(fs->label), b + 71, 11);
		snprintf(fs->uuid, sizeof(fs->uuid), "%04X-%04X",
		    dt_le16(b + 69), dt_le16(b + 67));
	} else if (fs->kind != DT_FS_FAT32 && b[38] == 0x29) {
		copy_label(fs->label, sizeof(fs->label), b + 43, 11);
		snprintf(fs->uuid, sizeof(fs->uuid), "%04X-%04X",
		    dt_le16(b + 41), dt_le16(b + 39));
	}
	if (strcmp(fs->label, "NO NAME") == 0)
		fs->label[0] = '\0';

	cap = (uint64_t)fatsz * bps * 8 / bits;
	if (clusters + 2 > cap)
		snprintf(fs->problem, sizeof(fs->problem), "the FAT has room "
		    "for %llu clusters, the filesystem has %llu",
		    (unsigned long long)(cap - 2),
		    (unsigned long long)clusters);
	else if (tot * bps > bytes)
		snprintf(fs->problem, sizeof(fs->problem),
		    "%s", DT_FS_TOOBIG);

	fatbytes = (size_t)fatsz * bps;
	if (fatbytes > FAT_MAXREAD || (fat = malloc(fatbytes)) == NULL)
		return 1;
	if (dt_read_bytes(src, start * src->secsize + (uint64_t)res * bps,
	    fatbytes, fat) == -1) {
		free(fat);
		return 1;
	}
	last = clusters + 1;
	if (last > cap - 1)
		last = cap - 1;
	nfree = 0;
	for (n = 2; n <= last; n++)
		if (fat_entry(fat, bits, n) == 0)
			nfree++;
	free(fat);
	fs->have_space = 1;
	fs->size = clusters * spc * bps;
	fs->free = nfree * spc * bps;
	return 1;
}

void
dt_fs_probe(const struct dt_src *src, uint64_t start, uint64_t size,
    struct dt_fs *fs)
{
	uint64_t bytes;
	uint8_t *b;

	memset(fs, 0, sizeof(*fs));
	if (size == 0 || size > UINT64_MAX / src->secsize)
		return;
	bytes = size * src->secsize;
	if (bytes < 4096 || start >= src->nsect || size > src->nsect - start)
		return;
	if ((b = malloc(4096)) == NULL)
		return;
	if (dt_read_bytes(src, start * src->secsize, 4096, b) == -1) {
		free(b);
		return;
	}
	if (memcmp(b + 3, "NTFS    ", 8) == 0)
		fs->kind = DT_FS_NTFS;
	else if (!probe_ffs(src, start, bytes, fs) && !probe_ext2(b, bytes, fs))
		probe_fat(src, start, b, bytes, fs);
	free(b);
}
