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
 * test_unit.c: the pure parts of disktool: byte order, CRC32, sizes,
 * GUIDs, device names, and the layout checks of dt_disk_check on disks
 * built here by hand. No disk and no root; the journal and the stopped
 * moves (test build, DISKTOOL_STOP) use files in /tmp.
 */
#include <sys/types.h>
#include <sys/disklabel.h>
#include <sys/wait.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "disktool.h"

static int checks, fails;

#define CHECK(cond) do {						\
	checks++;							\
	if (!(cond)) {							\
		fprintf(stderr, "%s:%d: failed: %s\n", __FILE__,	\
		    __LINE__, #cond);					\
		fails++;						\
	}								\
} while (0)

static struct dt_disk *
new_disk(uint64_t nsect, uint64_t bstart, uint64_t bend)
{
	struct dt_disk *d;

	if ((d = calloc(1, sizeof(*d))) == NULL)
		abort();
	d->secsize = 512;
	d->nsect = nsect;
	d->table = DT_TAB_MBR;
	d->obsd = -1;
	d->haslabel = 1;
	d->bstart = bstart;
	d->bend = bend;
	d->npart = DT_MAXPART;
	d->part['c' - 'a'].letter = 'c';
	d->part['c' - 'a'].size = nsect;
	return d;
}

static struct dt_part *
add_part(struct dt_disk *d, int letter, uint64_t off, uint64_t size,
    int fstype)
{
	struct dt_part *p = &d->part[letter - 'a'];

	p->letter = letter;
	p->off = off;
	p->size = size;
	p->fstype = (uint8_t)fstype;
	p->outer = -1;
	return p;
}

static void
test_bytes(void)
{
	const uint8_t b[8] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08 };

	CHECK(dt_le16(b) == 0x0201);
	CHECK(dt_le32(b) == 0x04030201);
	CHECK(dt_le64(b) == 0x0807060504030201ULL);
	CHECK(dt_crc32("123456789", 9) == 0xcbf43926U);
	CHECK(dt_crc32("", 0) == 0);
}

static void
test_human(void)
{
	char buf[16];

	dt_human(0, buf, sizeof(buf));
	CHECK(strcmp(buf, "0B") == 0);
	dt_human(1023, buf, sizeof(buf));
	CHECK(strcmp(buf, "1023B") == 0);
	dt_human(1024, buf, sizeof(buf));
	CHECK(strcmp(buf, "1.0K") == 0);
	dt_human(878ULL * 1024 * 1024, buf, sizeof(buf));
	CHECK(strcmp(buf, "878.0M") == 0);
	dt_human(4ULL << 30, buf, sizeof(buf));
	CHECK(strcmp(buf, "4.0G") == 0);
	dt_human(238ULL << 30 | 512ULL << 20, buf, sizeof(buf));
	CHECK(strcmp(buf, "238.5G") == 0);
}

static void
test_guid(void)
{
	const uint8_t g[16] = { 0xa0, 0xc7, 0x4c, 0x82, 0xa8, 0x36, 0xe3, 0x11,
	    0x89, 0x0a, 0x95, 0x25, 0x19, 0xad, 0x3f, 0x61 };
	char t[40];

	dt_guid_text(g, t, sizeof(t));
	CHECK(strcmp(t, "824CC7A0-36A8-11E3-890A-952519AD3F61") == 0);
	CHECK(strcmp(dt_gpt_name(t), "OpenBSD") == 0);
	CHECK(dt_gpt_name("00000000-0000-0000-0000-000000000001") == NULL);
	CHECK(strcmp(dt_mbr_name(0xa6), "OpenBSD") == 0);
	CHECK(strcmp(dt_fstype_name(FS_BSDFFS), "4.2BSD") == 0);
	CHECK(strcmp(dt_fstype_name(250), "unknown") == 0);
}

static void
test_devname(void)
{
	char disk[24];
	int l = 0;

	CHECK(dt_devname("/dev/sd1d", disk, sizeof(disk), &l) == 0);
	CHECK(strcmp(disk, "sd1") == 0 && l == 'd');
	CHECK(dt_devname("wd10a", disk, sizeof(disk), &l) == 0);
	CHECK(strcmp(disk, "wd10") == 0 && l == 'a');
	CHECK(dt_devname("0A1B2C3D4E5F6071.c", disk, sizeof(disk), &l) == 0);
	CHECK(strcmp(disk, "0a1b2c3d4e5f6071") == 0 && l == 'c');
	CHECK(dt_devname("/dev/sd1", disk, sizeof(disk), &l) == -1);
	CHECK(dt_devname("/dev/sd1q", disk, sizeof(disk), &l) == -1);
	CHECK(dt_devname("1sd1a", disk, sizeof(disk), &l) == -1);
	CHECK(dt_devname("sda", disk, sizeof(disk), &l) == -1);
	CHECK(dt_devname("tmpfs", disk, sizeof(disk), &l) == -1);
	CHECK(dt_devname("sd1d", disk, 3, &l) == -1);
}

/* Two partitions that overlap each other name each other. */
static void
test_overlap(void)
{
	struct dt_disk *d = new_disk(100000, 64, 100000);
	struct dt_part *a, *b, *e;

	a = add_part(d, 'a', 64, 10000, FS_BSDFFS);
	b = add_part(d, 'b', 5000, 10000, FS_SWAP);
	e = add_part(d, 'e', 20000, 1000, FS_BSDFFS);
	dt_disk_check(d);
	CHECK(a->issues == DT_ISS_OVERLAP && strcmp(a->overlaps, "b") == 0);
	CHECK(b->issues == DT_ISS_OVERLAP && strcmp(b->overlaps, "a") == 0);
	CHECK(e->issues == 0 && e->overlaps[0] == '\0');
	CHECK(a->origin == DT_OWN && e->origin == DT_OWN);
	free(d);
}

/* A filesystem mounted from c: every other partition overlaps data in use. */
static void
test_c_in_use(void)
{
	struct dt_disk *d = new_disk(100000, 64, 100000);
	struct dt_part *a, *k;

	d->part['c' - 'a'].fstype = FS_BSDFFS;
	d->part['c' - 'a'].use = DT_USE_MOUNTED;
	a = add_part(d, 'a', 64, 1000, FS_BSDFFS);
	k = add_part(d, 'k', 50000, 1000, FS_BSDFFS);
	dt_disk_check(d);
	CHECK(a->issues == DT_ISS_INUSE);
	CHECK(k->issues == DT_ISS_INUSE);
	CHECK(d->part['c' - 'a'].issues == 0);
	free(d);
}

/* A filesystem on c that is not mounted: the letters on it are marked. */
static void
test_fs_on_c(void)
{
	struct dt_disk *d = new_disk(100000, 64, 100000);
	struct dt_part *a;

	d->part['c' - 'a'].fstype = FS_BSDFFS;
	a = add_part(d, 'a', 64, 1000, FS_BSDFFS);
	dt_disk_check(d);
	CHECK(a->issues == 0);		/* nothing found on c: no mark */

	d->part['c' - 'a'].fs.kind = DT_FS_FFS2;
	a->issues = 0;
	dt_disk_check(d);
	CHECK(a->issues == DT_ISS_ONC);
	free(d);
}

/*
 * An attached softraid chunk is in use, and so is anything on top of it.
 * When the volumes are not known (bio), each RAID partition is in use; a
 * chunk that is not attached, or one in an image, is not.
 */
static void
test_raid(void)
{
	struct dt_disk *d = new_disk(100000, 64, 100000);
	struct dt_part *a, *b, *e;
	struct dt_bio bio;
	char buf[512];

	dt_strlcpy(d->name, "sd9", sizeof(d->name));
	a = add_part(d, 'a', 64, 10000, FS_RAID);
	b = add_part(d, 'b', 9000, 1000, FS_BSDFFS);
	e = add_part(d, 'e', 20000, 10000, FS_RAID);
	memset(&bio, 0, sizeof(bio));
	dt_bio_apply(&bio, d);
	dt_disk_check(d);
	CHECK(a->use == DT_USE_RAID && e->use == DT_USE_RAID);
	CHECK(b->issues == (DT_ISS_OVERLAP | DT_ISS_INUSE));
	dt_part_notes(d, a, buf, sizeof(buf));
	CHECK(strcmp(buf, "in use: softraid chunk; overlaps b") == 0);

	/* sd3 is a RAID 1 of sd9a and sd8a: e is not attached. */
	a->use = e->use = 0;
	bio.ok = 1;
	bio.nvol = 1;
	dt_strlcpy(bio.vol[0].dev, "sd3", sizeof(bio.vol[0].dev));
	bio.vol[0].level = 1;
	bio.vol[0].status = 2;		/* degraded */
	bio.vol[0].nchunk = 2;
	dt_strlcpy(bio.vol[0].chunk[0], "sd9a", sizeof(bio.vol[0].chunk[0]));
	dt_strlcpy(bio.vol[0].chunk[1], "sd8a", sizeof(bio.vol[0].chunk[1]));
	bio.vol[0].cstatus[1] = 1;	/* offline */
	a->sr.valid = 1;
	a->sr.level = 1;
	a->sr.nchunk = 2;
	e->sr.valid = 1;
	e->sr.level = 'C';
	e->sr.nchunk = 1;
	dt_bio_apply(&bio, d);
	dt_disk_check(d);
	CHECK(a->use == DT_USE_RAID && strcmp(a->srdev, "sd3") == 0);
	CHECK(e->use == 0 && !d->isvol);
	CHECK(b->issues == (DT_ISS_OVERLAP | DT_ISS_INUSE));
	dt_part_notes(d, a, buf, sizeof(buf));
	CHECK(strcmp(buf, "in use: softraid RAID 1 sd3, chunk 1 of 2; "
	    "overlaps b") == 0);
	dt_part_notes(d, e, buf, sizeof(buf));
	CHECK(strcmp(buf, "softraid CRYPTO, chunk 1 of 1, not attached") == 0);

	/* The volume itself. */
	dt_strlcpy(d->name, "sd3", sizeof(d->name));
	dt_bio_apply(&bio, d);
	CHECK(d->isvol);
	dt_vol_line(d, buf, sizeof(buf));
	CHECK(strcmp(buf, "softraid RAID 1 volume, degraded: chunks sd9a, "
	    "sd8a (offline)") == 0);

	/* An image: no chunk is attached, whatever bio says. */
	a->use = e->use = 0;
	d->image = 1;
	memset(&bio, 0, sizeof(bio));
	dt_bio_apply(&bio, d);
	dt_disk_check(d);
	CHECK(a->use == 0 && e->use == 0 && !d->isvol);
	dt_part_notes(d, e, buf, sizeof(buf));
	CHECK(strcmp(buf, "softraid CRYPTO, chunk 1 of 1") == 0);
	free(d);
}

/* Letters outside the OpenBSD area: from an MBR entry, or stale. */
static void
test_origins(void)
{
	struct dt_disk *d = new_disk(100000, 2048, 100000);
	struct dt_part *i, *j, *a;

	d->nouter = 2;
	d->outer[0].index = 0;
	d->outer[0].mbrtype = 0xef;
	d->outer[0].start = 64;
	d->outer[0].size = 1000;
	d->outer[1].index = 3;
	d->outer[1].mbrtype = 0xa6;
	d->outer[1].start = 2048;
	d->outer[1].size = 97952;
	d->outer[1].openbsd = 1;
	d->obsd = 1;
	a = add_part(d, 'a', 2048, 1000, FS_BSDFFS);
	i = add_part(d, 'i', 64, 1000, FS_MSDOS);
	j = add_part(d, 'j', 1100, 500, FS_MSDOS);
	dt_disk_check(d);
	CHECK(a->origin == DT_OWN && a->issues == 0);
	CHECK(i->origin == DT_FROM_OUTER && i->outer == 0);
	CHECK(d->outer[0].letter == 'i');
	CHECK(j->origin == DT_STALE && (j->issues & DT_ISS_OUTSIDE));
	free(d);
}

static void
test_outside_pastend(void)
{
	struct dt_disk *d = new_disk(100000, 64, 90000);
	struct dt_part *e, *f;

	e = add_part(d, 'e', 85000, 10000, FS_BSDFFS);
	f = add_part(d, 'f', 89000, 20000, FS_BSDFFS);
	dt_disk_check(d);
	CHECK(e->origin == DT_OWN && (e->issues & DT_ISS_OUTSIDE));
	CHECK(f->issues & DT_ISS_PASTEND);
	CHECK(strcmp(e->overlaps, "f") == 0);
	free(d);
}

/* Free space: gaps of 1 MiB and more in the OpenBSD area. */
static void
test_free(void)
{
	struct dt_disk *d = new_disk(100000, 64, 100000);

	add_part(d, 'a', 64, 10000, FS_BSDFFS);		/* to 10064 */
	add_part(d, 'b', 11000, 10000, FS_SWAP);	/* gap of 936: too small */
	add_part(d, 'd', 30000, 10000, FS_BSDFFS);	/* gap 21000-30000 */
	add_part(d, 'i', 0, 64, FS_MSDOS);		/* stale: not counted */
	dt_disk_check(d);
	CHECK(d->nlfree == 2);
	CHECK(d->lfree[0].start == 21000 && d->lfree[0].size == 9000);
	CHECK(d->lfree[1].start == 40000 && d->lfree[1].size == 60000);
	free(d);
}

/* Outer table: entries that overlap or go past the end give warnings. */
static void
test_outer_warnings(void)
{
	struct dt_disk *d = new_disk(100000, 64, 100000);

	d->haslabel = 0;
	d->nouter = 3;
	d->outer[0].index = 0;
	d->outer[0].start = 64;
	d->outer[0].size = 5000;
	d->outer[1].index = 1;
	d->outer[1].start = 4000;
	d->outer[1].size = 5000;
	d->outer[2].index = 2;
	d->outer[2].start = 90000;
	d->outer[2].size = 20000;
	dt_disk_check(d);
	CHECK(d->nwarn == 2);
	CHECK(strstr(d->warn[0], "past the end") != NULL ||
	    strstr(d->warn[1], "past the end") != NULL);
	CHECK(strstr(d->warn[0], "0 and 1 overlap") != NULL ||
	    strstr(d->warn[1], "0 and 1 overlap") != NULL);
	free(d);
}

static void
set_entry(uint8_t *s0, int i, uint8_t type, uint32_t start, uint32_t size)
{
	uint8_t *e = s0 + 446 + 16 * i;

	e[4] = type;
	e[8] = start & 0xff;
	e[9] = (start >> 8) & 0xff;
	e[10] = (start >> 16) & 0xff;
	e[11] = (start >> 24) & 0xff;
	e[12] = size & 0xff;
	e[13] = (size >> 8) & 0xff;
	e[14] = (size >> 16) & 0xff;
	e[15] = (size >> 24) & 0xff;
}

/* The kernel's rule for a protective MBR (gpt_chk_mbr). */
static void
test_protective(void)
{
	uint8_t s0[512];
	const char *why;

	memset(s0, 0, sizeof(s0));
	s0[510] = 0x55;
	s0[511] = 0xaa;
	CHECK(dt_mbr_protective(s0, 1000, &why) == 0 && why == NULL);
	set_entry(s0, 0, 0xee, 1, 999);
	CHECK(dt_mbr_protective(s0, 1000, &why) == 1);
	set_entry(s0, 0, 0xee, 1, 0xffffffffU);
	CHECK(dt_mbr_protective(s0, 1000, &why) == 1);
	set_entry(s0, 0, 0xee, 1, 1000);
	CHECK(dt_mbr_protective(s0, 1000, &why) == 0 &&
	    strstr(why, "larger than the disk") != NULL);
	set_entry(s0, 0, 0xee, 2, 998);
	CHECK(dt_mbr_protective(s0, 1000, &why) == 0 &&
	    strstr(why, "sector 1") != NULL);
	/* A hybrid MBR: the kernel reads the MBR. */
	set_entry(s0, 0, 0xee, 1, 999);
	set_entry(s0, 1, 0x0c, 64, 100);
	CHECK(dt_mbr_protective(s0, 1000, &why) == 0 &&
	    strstr(why, "hybrid") != NULL);
	/* The kernel counts an entry as used by its type only. */
	set_entry(s0, 1, 0, 64, 100);
	CHECK(dt_mbr_protective(s0, 1000, &why) == 1);
	/* The 0xEE entry need not be the first one. */
	set_entry(s0, 0, 0, 0, 0);
	set_entry(s0, 3, 0xee, 1, 999);
	CHECK(dt_mbr_protective(s0, 1000, &why) == 1);
}

/* In a hybrid MBR the 0xEE entry covers the others: no overlap warning. */
static void
test_hybrid_overlap(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);

	d->haslabel = 0;
	d->nouter = 2;
	d->outer[0].index = 0;
	d->outer[0].mbrtype = 0xee;
	d->outer[0].start = 1;
	d->outer[0].size = 99999;
	d->outer[1].index = 1;
	d->outer[1].mbrtype = 0x0c;
	d->outer[1].start = 64;
	d->outer[1].size = 5000;
	dt_disk_check(d);
	CHECK(d->nwarn == 0);
	free(d);
}

static void
set_outer(struct dt_disk *d, int i, int index, uint8_t type, uint64_t start,
    uint64_t size)
{
	d->outer[i].index = index;
	d->outer[i].mbrtype = type;
	d->outer[i].start = start;
	d->outer[i].size = size;
	d->outer[i].extended = type == 0x05 || type == 0x0f;
	d->outer[i].openbsd = type == 0xa6;
	if (type == 0xa6)
		d->obsd = i;
	if (i >= d->nouter)
		d->nouter = i + 1;
}

/* Rows in disk order: logical entries and the label indented. */
static void
test_rows(void)
{
	struct dt_disk *d = new_disk(100000, 60000, 90000);
	struct dt_row rows[DT_MAXROW];
	char name[32];
	int n;

	set_outer(d, 0, 0, 0x83, 64, 10000);
	set_outer(d, 1, 1, 0x0f, 20000, 40000);
	set_outer(d, 2, 4, 0x07, 20064, 10000);
	d->outer[1].ebr = d->outer[2].ebr = 20000;
	set_outer(d, 3, 3, 0xa6, 60000, 30000);
	add_part(d, 'a', 60000, 10000, FS_BSDFFS);
	dt_disk_check(d);
	n = dt_view_rows(d, rows, DT_MAXROW);
	/* disk, MBR 0, free, MBR 1, MBR 4, free, MBR 3, a, free, c, free */
	CHECK(n == 11);
	CHECK(rows[0].kind == DT_ROW_DISK);
	CHECK(rows[1].kind == DT_ROW_OUTER && rows[1].index == 0);
	CHECK(rows[2].kind == DT_ROW_OFREE && rows[2].start == 10064);
	CHECK(rows[3].kind == DT_ROW_OUTER && rows[3].index == 1 &&
	    rows[3].depth == 0);
	CHECK(rows[4].kind == DT_ROW_OUTER && rows[4].index == 2 &&
	    rows[4].depth == 1);
	/* The free space in the extended entry, under it (Phase 15). */
	CHECK(rows[5].kind == DT_ROW_OFREE && rows[5].start == 30064 &&
	    rows[5].depth == 1);
	CHECK(rows[6].kind == DT_ROW_OUTER && rows[6].index == 3);
	CHECK(rows[7].kind == DT_ROW_PART && rows[7].depth == 1 &&
	    d->part[rows[7].index].letter == 'a');
	CHECK(rows[8].kind == DT_ROW_LFREE && rows[8].start == 70000);
	CHECK(rows[9].kind == DT_ROW_PART && d->part[rows[9].index].letter ==
	    'c');
	CHECK(rows[10].kind == DT_ROW_OFREE && rows[10].start == 90000);
	dt_row_name(d, &rows[4], name, sizeof(name));
	CHECK(strcmp(name, "  MBR 4") == 0);
	dt_row_name(d, &rows[7], name, sizeof(name));
	CHECK(strcmp(name, "  a") == 0);
	free(d);
}

/* A disklabel with no OpenBSD partition in the MBR: a "label" row. */
static void
test_rows_label_only(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	struct dt_row rows[DT_MAXROW];
	int n;

	set_outer(d, 0, 0, 0x0c, 64, 1000);
	add_part(d, 'a', 2000, 1000, FS_BSDFFS);
	n = dt_view_rows(d, rows, DT_MAXROW);
	CHECK(n == 5);
	CHECK(rows[2].kind == DT_ROW_LABEL);
	CHECK(rows[3].kind == DT_ROW_PART && rows[3].depth == 1);
	free(d);
}

/* The bar: proportional cells, one cell at least, free space first. */
static void
test_bar(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	struct dt_row rows[DT_MAXROW];
	struct dt_seg segs[DT_MAXROW];
	int n, nrows, i, sa = -1, sb = -1;

	d->table = DT_TAB_NONE;
	add_part(d, 'a', 0, 50000, FS_BSDFFS);
	add_part(d, 'b', 50000, 1, FS_SWAP);
	dt_disk_check(d);
	nrows = dt_view_rows(d, rows, DT_MAXROW);
	n = dt_view_bar(d, rows, nrows, 100, segs, DT_MAXROW);
	/* free, a, b; c holds no data, so it is not in the bar */
	CHECK(n == 3);
	CHECK(rows[segs[0].row].kind == DT_ROW_LFREE);
	for (i = 0; i < n; i++)
		if (rows[segs[i].row].kind == DT_ROW_PART) {
			if (d->part[rows[segs[i].row].index].letter == 'a')
				sa = i;
			else
				sb = i;
		}
	CHECK(sa >= 0 && segs[sa].x0 == 0 && segs[sa].x1 == 50);
	CHECK(sb >= 0 && segs[sb].x0 == 50 && segs[sb].x1 == 51);
	free(d);
}

/* Free space of the MBR is drawn before a partition that lies in it. */
static void
test_bar_free_under(void)
{
	struct dt_disk *d = new_disk(100000, 0, 50000);
	struct dt_row rows[DT_MAXROW];
	struct dt_seg segs[DT_MAXROW];
	int n, nrows, i, last = -1;

	set_outer(d, 0, 3, 0xa6, 0, 50000);
	add_part(d, 'f', 80000, 10000, FS_BSDFFS);
	dt_disk_check(d);
	nrows = dt_view_rows(d, rows, DT_MAXROW);
	n = dt_view_bar(d, rows, nrows, 100, segs, DT_MAXROW);
	for (i = 0; i < n; i++)
		if (rows[segs[i].row].kind == DT_ROW_PART)
			last = i;
		else
			CHECK(last == -1);
	CHECK(last == n - 1);
	free(d);
}

/* The 0xEE entry of a hybrid MBR covers the disk: not in the bar. */
static void
test_bar_hybrid(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	struct dt_row rows[DT_MAXROW];
	struct dt_seg segs[DT_MAXROW];
	int n, nrows, i;

	d->haslabel = 0;
	set_outer(d, 0, 0, 0xee, 1, 99999);
	set_outer(d, 1, 1, 0x0c, 64, 10000);
	nrows = dt_view_rows(d, rows, DT_MAXROW);
	n = dt_view_bar(d, rows, nrows, 100, segs, DT_MAXROW);
	CHECK(n == 1);
	for (i = 0; i < n; i++)
		CHECK(d->outer[rows[segs[i].row].index].mbrtype == 0x0c);
	free(d);
}

/* What the bar marks for the selected row. */
static void
test_bar_marked(void)
{
	struct dt_disk *d = new_disk(100000, 20000, 100000);
	struct dt_row rows[DT_MAXROW];
	int n, i, efi = -1, obsd = -1, a = -1, e = -1;

	d->table = DT_TAB_GPT;
	set_outer(d, 0, 0, 0, 64, 10000);
	set_outer(d, 1, 1, 0, 20000, 80000);
	d->outer[1].openbsd = 1;
	d->obsd = 1;
	add_part(d, 'a', 20000, 10000, FS_BSDFFS);
	add_part(d, 'i', 64, 10000, FS_MSDOS);
	dt_disk_check(d);
	CHECK(d->part['i' - 'a'].origin == DT_FROM_OUTER);
	n = dt_view_rows(d, rows, DT_MAXROW);
	for (i = 0; i < n; i++) {
		if (rows[i].kind == DT_ROW_OUTER)
			*(rows[i].index == 0 ? &efi : &obsd) = i;
		if (rows[i].kind == DT_ROW_PART)
			*(d->part[rows[i].index].letter == 'a' ? &a : &e) = i;
	}
	if (efi < 0 || obsd < 0 || a < 0 || e < 0) {
		CHECK(0);
		free(d);
		return;
	}
	/* i, from GPT 0, marks the EFI entry; a marks only itself. */
	CHECK(dt_bar_marked(d, rows, e, efi) == 1);
	CHECK(dt_bar_marked(d, rows, a, efi) == 0);
	CHECK(dt_bar_marked(d, rows, a, a) == 1);
	/* The OpenBSD entry and the disk mark what is inside them. */
	CHECK(dt_bar_marked(d, rows, obsd, a) == 1);
	CHECK(dt_bar_marked(d, rows, obsd, efi) == 0);
	CHECK(dt_bar_marked(d, rows, 0, efi) == 1);
	free(d);
}

/* The info dialogue does not repeat what its filesystem lines show. */
static void
test_info(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	static char lines[DT_MAXINFO][DT_INFOLEN];
	struct dt_row r;
	struct dt_part *p;
	char title[64];
	int n, i, vol = 0;

	p = add_part(d, 'a', 64, 2048, FS_MSDOS);
	p->fs.kind = DT_FS_FAT16;
	dt_strlcpy(p->fs.label, "VOL", sizeof(p->fs.label));
	p->use = DT_USE_MOUNTED;
	dt_disk_check(d);
	memset(&r, 0, sizeof(r));
	r.kind = DT_ROW_PART;
	r.start = 64;
	r.size = 2048;
	n = dt_view_info(d, &r, title, sizeof(title), lines, DT_MAXINFO);
	CHECK(strcmp(title, "partition a") == 0);
	CHECK(n > 2 && strcmp(lines[1], "place: sectors 64 to 2111 (2048 "
	    "sectors, 1.0M)") == 0);
	for (i = 0; i < n; i++)
		if (strstr(lines[i], "VOL") != NULL)
			vol++;
	CHECK(vol == 1);
	CHECK(strcmp(lines[n - 1], "- in use: mounted") == 0);
	free(d);
}

static void
test_flags(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	struct dt_row r;
	char buf[128];
	int bad;

	add_part(d, 'a', 64, 1000, FS_BSDFFS)->use = DT_USE_MOUNTED;
	add_part(d, 'b', 500, 1000, FS_SWAP);
	dt_disk_check(d);
	memset(&r, 0, sizeof(r));
	r.kind = DT_ROW_PART;
	r.index = 'b' - 'a';
	/* On data in use: named by the letter, or the mount point */
	dt_row_flag(d, &r, buf, sizeof(buf), &bad);
	CHECK(strcmp(buf, "overlaps a") == 0 && bad == 1);
	dt_part_notes(d, &d->part[1], buf, sizeof(buf));
	CHECK(strstr(buf, "overlaps a, which is in use: writing here") != NULL);
	dt_strlcpy(d->part[0].mount, "/cache", sizeof(d->part[0].mount));
	d->part[0].mounted = 1;
	dt_row_flag(d, &r, buf, sizeof(buf), &bad);
	CHECK(strcmp(buf, "overlaps /cache") == 0 && bad == 1);
	/* 15 characters of room: "overlaps /cache" just fits */
	dt_row_flag(d, &r, buf, 16, &bad);
	CHECK(strcmp(buf, "overlaps /cache") == 0);
	dt_row_flag(d, &r, buf, 15, &bad);
	CHECK(strcmp(buf, "overlaps a") == 0);
	dt_part_notes(d, &d->part[1], buf, sizeof(buf));
	CHECK(strstr(buf, "overlaps a, which is mounted on /cache: writing "
	    "here would destroy its data") != NULL);
	/* a once: not also in the plain list of overlaps */
	CHECK(strncmp(buf, "overlaps a, which", 17) == 0);
	r.index = 0;
	dt_row_flag(d, &r, buf, sizeof(buf), &bad);
	CHECK(strcmp(buf, "overlaps b") == 0 && bad == 1);
	/* Swap in use under a */
	d->part[0].use = 0;
	d->part[1].use = DT_USE_SWAP;
	dt_disk_check(d);
	dt_row_flag(d, &r, buf, sizeof(buf), &bad);
	CHECK(strcmp(buf, "overlaps swap b") == 0 && bad == 1);
	dt_part_notes(d, &d->part[0], buf, sizeof(buf));
	CHECK(strncmp(buf, "overlaps b, which is swap in use", 32) == 0);
	free(d);

	d = new_disk(100000, 0, 100000);
	add_part(d, 'a', 64, 1000, FS_BSDFFS)->use = DT_USE_MOUNTED;
	dt_disk_check(d);
	dt_row_flag(d, &r, buf, sizeof(buf), &bad);
	CHECK(strcmp(buf, "mounted") == 0 && bad == 0);
	r.kind = DT_ROW_DISK;
	dt_row_flag(d, &r, buf, sizeof(buf), &bad);
	CHECK(strcmp(buf, "MBR, empty") == 0 && bad == 0);
	/* Type is the type of a partition: blank on the disk row */
	dt_row_type(d, &r, buf, sizeof(buf));
	CHECK(buf[0] == '\0');
	dt_warn(d, "%s", "test");
	dt_row_flag(d, &r, buf, sizeof(buf), &bad);
	CHECK(strcmp(buf, "MBR, empty; 1 warning") == 0 && bad == 1);
	dt_row_notes(d, &r, buf, sizeof(buf));
	CHECK(strncmp(buf, "MBR, no entries; 100000 sectors", 31) == 0);
	d->nouter = 1;
	d->newtable = 1;
	d->table = DT_TAB_GPT;
	dt_row_flag(d, &r, buf, sizeof(buf), &bad);
	CHECK(strcmp(buf, "new GPT; 1 warning") == 0);
	d->table = DT_TAB_NONE;
	dt_row_flag(d, &r, buf, sizeof(buf), &bad);
	CHECK(strcmp(buf, "no table; 1 warning") == 0);
	/* The label row: a table too, so Type is blank and Notes says it */
	r.kind = DT_ROW_LABEL;
	dt_row_type(d, &r, buf, sizeof(buf));
	CHECK(buf[0] == '\0');
	dt_row_flag(d, &r, buf, sizeof(buf), &bad);
	CHECK(strcmp(buf, "disklabel") == 0 && bad == 0);
	d->table = DT_TAB_MBR;
	dt_row_notes(d, &r, buf, sizeof(buf));
	CHECK(strstr(buf, "with no OpenBSD partition in the MBR") != NULL);
	free(d);
}

/* Operations: a disk with an MBR, the OpenBSD partition at 64. */
static struct dt_disk *
ops_disk(void)
{
	struct dt_disk *d = new_disk(1048576, 64, 1048576);

	d->haslabel = 0;
	d->npart = 0;
	memset(d->part, 0, sizeof(d->part));
	set_outer(d, 0, 3, 0xa6, 64, 1048512);
	dt_disk_check(d);
	return d;
}

static int
try_op(struct dt_disk *d, const char *line, char *err, size_t size)
{
	struct dt_op op;
	struct dt_disk *tmp = malloc(sizeof(*tmp));
	int rc;

	if (tmp == NULL)
		abort();
	if ((rc = dt_op_parse(line, &op, err, size)) <= 0) {
		free(tmp);
		return rc == 0 ? -2 : -1;
	}
	*tmp = *d;
	if ((rc = dt_op_apply(tmp, &op, err, size)) == 0)
		*d = *tmp;
	free(tmp);
	return rc;
}

static void
test_op_parse(void)
{
	struct dt_op op;
	char err[256];

	CHECK(dt_op_parse("  # a comment", &op, err, sizeof(err)) == 0);
	CHECK(dt_op_parse("", &op, err, sizeof(err)) == 0);
	CHECK(dt_op_parse("grow a", &op, err, sizeof(err)) == -1 &&
	    strstr(err, "unknown operation") != NULL);
	CHECK(dt_op_parse("delete q", &op, err, sizeof(err)) == -1);
	CHECK(dt_op_parse("delete mbr", &op, err, sizeof(err)) == -1);
	CHECK(dt_op_parse("create a", &op, err, sizeof(err)) == -1 &&
	    strstr(err, "size=") != NULL);
	CHECK(dt_op_parse("delete a size=1G", &op, err, sizeof(err)) == -1 &&
	    strstr(err, "does not take") != NULL);
	CHECK(dt_op_parse("create a size=1G fs=zfs", &op, err, sizeof(err)) ==
	    -1);
	CHECK(dt_op_parse("create gpt1 size=1G", &op, err, sizeof(err)) == -1 &&
	    strstr(err, "type=") != NULL);
	CHECK(dt_op_parse("flags gpt1 name=\"a b", &op, err, sizeof(err)) ==
	    -1);
	CHECK(dt_op_parse("flags  gpt12   name=\"EFI sys\"", &op, err,
	    sizeof(err)) == 1);
	CHECK(op.kind == DT_OP_FLAGS && op.entry == 12 &&
	    op.table == DT_TAB_GPT && strcmp(op.name, "EFI sys") == 0);
	CHECK(strcmp(op.text, "flags gpt12 name=\"EFI sys\"") == 0);
}

static void
test_op_create(void)
{
	struct dt_disk *d = ops_disk();
	struct dt_part *p;
	char err[256];

	/* The label is made by the first create; starts on 1 MiB. */
	CHECK(!d->haslabel);
	CHECK(try_op(d, "create a size=1M", err, sizeof(err)) == 0);
	p = &d->part[0];
	CHECK(d->haslabel && d->newlabel && d->bstart == 64);
	CHECK(p->letter == 'a' && p->off == 2048 && p->size == 2048);
	CHECK(p->fstype == FS_BSDFFS && p->planfs == DT_FS_FFS2 &&
	    p->plan == (DT_PLAN_NEW | DT_PLAN_FORMAT));
	/* Sectors, %, rest, at= */
	CHECK(try_op(d, "create b size=4096 fs=swap", err, sizeof(err)) == 0);
	CHECK(d->part[1].off == 4096 && d->part[1].size == 4096 &&
	    d->part[1].fstype == FS_SWAP && d->part[1].planfs == 0);
	CHECK(try_op(d, "create e at=100000 size=1000", err, sizeof(err)) ==
	    0);
	CHECK(d->part[4].off == 100000 && d->part[4].size == 1000);
	CHECK(try_op(d, "create f size=50% fs=none", err, sizeof(err)) == 0);
	/* 50% of the first free space: 8192 to 100000 */
	CHECK(d->part[5].off == 8192 && d->part[5].size == 45904 &&
	    d->part[5].plan == DT_PLAN_NEW);
	CHECK(try_op(d, "create g size=rest fstype=MSDOS fs=fat32 "
	    "label=EFISYS", err, sizeof(err)) == -1 &&
	    strstr(err, "too small for FAT32") != NULL);
	CHECK(try_op(d, "create g size=rest fstype=MSDOS fs=fat16 "
	    "label=EFISYS", err, sizeof(err)) == 0);
	CHECK(d->part[6].off == 55296 && d->part[6].off + d->part[6].size ==
	    100000);
	/* Refusals */
	CHECK(try_op(d, "create a size=1M", err, sizeof(err)) == -1 &&
	    strstr(err, "exists") != NULL);
	CHECK(try_op(d, "create c size=1M", err, sizeof(err)) == -1);
	CHECK(try_op(d, "create h size=100G", err, sizeof(err)) == -1 &&
	    strstr(err, "largest") != NULL);
	CHECK(try_op(d, "create h at=4096 size=1", err, sizeof(err)) == -1 &&
	    strstr(err, "not in free space") != NULL);
	CHECK(try_op(d, "create h size=1M fstype=swap fs=ffs2", err,
	    sizeof(err)) == -1 && strstr(err, "needs fstype 4.2BSD") != NULL);
	CHECK(try_op(d, "create h size=1M fs=ffs2 label=X", err,
	    sizeof(err)) == -1);
	CHECK(try_op(d, "create h size=1M fs=swap mount=/x", err,
	    sizeof(err)) == -1);
	CHECK(try_op(d, "create mbr1 size=1M type=linux", err, sizeof(err)) ==
	    -1 && strstr(err, "no free space") != NULL);
	CHECK(try_op(d, "create gpt1 size=1M type=linux", err, sizeof(err)) ==
	    -1 && strstr(err, "mbr0") != NULL);
	CHECK(try_op(d, "create mbr5 size=1M type=linux", err, sizeof(err)) ==
	    -1 && strstr(err, "logical") != NULL);
	CHECK(try_op(d, "init gpt", err, sizeof(err)) == -1);
	free(d);
}

static void
test_op_rules(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	char err[256];

	/* The case of section 2: a filesystem on c, letters on top of it. */
	d->part['c' - 'a'].fstype = FS_BSDFFS;
	d->part['c' - 'a'].fs.kind = DT_FS_FFS2;
	d->part['c' - 'a'].use = DT_USE_MOUNTED;
	add_part(d, 'a', 64, 1000, FS_BSDFFS);
	add_part(d, 'b', 2000, 1000, FS_SWAP)->use = DT_USE_SWAP;
	add_part(d, 'd', 5000, 8000, FS_BSDFFS)->fs.kind = DT_FS_FFS2;
	dt_disk_check(d);
	CHECK(try_op(d, "format a fs=ffs2", err, sizeof(err)) == -1 &&
	    strstr(err, "data in use") != NULL);
	CHECK(try_op(d, "type a fstype=swap", err, sizeof(err)) == 0);
	CHECK(try_op(d, "delete b", err, sizeof(err)) == -1 &&
	    strstr(err, "swap in use") != NULL);
	CHECK(try_op(d, "check b", err, sizeof(err)) == -1);
	CHECK(try_op(d, "check c", err, sizeof(err)) == -1 &&
	    strstr(err, "mounted") != NULL);
	CHECK(try_op(d, "delete c", err, sizeof(err)) == -1);
	CHECK(try_op(d, "format c fs=ffs2", err, sizeof(err)) == -1);
	CHECK(try_op(d, "mount c path=/data", err, sizeof(err)) == 0);
	CHECK(try_op(d, "delete a", err, sizeof(err)) == 0);
	CHECK(d->part[0].letter == 0);
	CHECK(try_op(d, "check d repair=yes", err, sizeof(err)) == 0);
	CHECK(d->part[3].plan == (DT_PLAN_CHECK | DT_PLAN_REPAIR));
	CHECK(try_op(d, "format d fs=fat16", err, sizeof(err)) == -1 &&
	    strstr(err, "data in use") != NULL);
	/* With nothing on c, d may be formatted. */
	d->part['c' - 'a'].use = 0;
	d->part['c' - 'a'].fs.kind = DT_FS_NONE;
	dt_disk_check(d);
	CHECK(try_op(d, "mount d path=relative", err, sizeof(err)) == -1);
	CHECK(try_op(d, "format d fs=ffs2 label=X", err, sizeof(err)) == -1);
	CHECK(try_op(d, "format d fs=swap", err, sizeof(err)) == -1);
	CHECK(try_op(d, "format d fs=fat16 label=DATA", err, sizeof(err)) ==
	    0);
	CHECK(d->part[3].fstype == FS_MSDOS && d->part[3].fs.kind ==
	    DT_FS_FAT16 && strcmp(d->part[3].fs.label, "DATA") == 0);
	CHECK(try_op(d, "type d fstype=4.2BSD", err, sizeof(err)) == -1 &&
	    strstr(err, "stays MSDOS") != NULL);
	free(d);
}

/* A blank disk of nsect sectors, and the ops of lines applied to it. */
static struct dt_disk *
build(uint64_t nsect, const char *const *lines)
{
	struct dt_disk *d = new_disk(nsect, 0, nsect);
	char err[256];
	int i;

	d->table = DT_TAB_NONE;
	d->haslabel = 0;
	d->npart = 0;
	memset(d->part, 0, sizeof(d->part));
	dt_disk_check(d);
	for (i = 0; lines[i] != NULL; i++)
		if (try_op(d, lines[i], err, sizeof(err)) != 0) {
			printf("build: %s: %s\n", lines[i], err);
			abort();
		}
	dt_new_ids(d);
	return d;
}

/*
 * Writes the tables of d to a new image, as Apply does, with boot code
 * in sector 0; reads it back into got. Returns 0, or -1 on an error.
 */
static int
write_read(struct dt_disk *d, struct dt_disk *got)
{
	char path[] = "/tmp/disktool-unit.XXXXXXXXXX", err[256];
	struct dt_src s;
	struct dt_gptbuf g;
	struct disklabel l;
	uint8_t old[512], s0[512];
	int fd, rc = -1;

	if ((fd = mkstemp(path)) == -1 ||
	    ftruncate(fd, (off_t)(d->nsect * 512)) == -1)
		return -1;
	close(fd);
	dt_strlcpy(d->name, path, sizeof(d->name));
	d->image = 1;
	memset(old, 0, sizeof(old));
	memset(old, 0x90, 440);		/* boot code */
	old[510] = 0x55;
	old[511] = 0xaa;
	if (dt_open_rw(d, &s, err, sizeof(err)) == -1)
		goto out;
	if (dt_write(&s, 0, 1, old) == -1)
		goto out;
	if (d->table == DT_TAB_GPT) {
		if (dt_gpt_build(d, &g, err, sizeof(err)) == -1)
			goto out;
		dt_write(&s, g.bentlba, g.entsect, g.ents);
		dt_write(&s, g.balt, 1, g.bak);
		dt_write(&s, g.pentlba, g.entsect, g.ents);
		dt_write(&s, 1, 1, g.pri);
		dt_gpt_free(&g);
	}
	if (dt_mbr_build(d, old, s0, err, sizeof(err)) == -1 ||
	    dt_write(&s, 0, 1, s0) == -1)
		goto out;
	if (d->haslabel) {
		dt_label_default(d, &l);
		dt_label_fill(d, &l);
		if (dt_putlabel(&s, d->labelsect, &l, err, sizeof(err)) == -1)
			goto out;
	}
	dt_close(&s);
	if (dt_open_image(path, 512, &s, err, sizeof(err)) == -1 ||
	    dt_disk_read(&s, got) == -1)
		goto out;
	dt_disk_check(got);
	rc = 0;
	CHECK(dt_read(&s, 0, 1, s0) == 0 && memcmp(s0, old, 440) == 0);
out:
	dt_close(&s);
	unlink(path);
	return rc;
}

static void
test_write_gpt(void)
{
	static const char *const q[] = { "init gpt",
	    "create gpt0 size=8M type=efi name=ESP bootable=yes",
	    "create gpt1 size=rest type=openbsd name=\"Open BSD\"",
	    "create a size=8M fs=none", "create b size=4M fstype=swap", NULL };
	struct dt_disk *d = build(131072, q), *got = malloc(sizeof(*got));
	char why[256] = "";

	if (got == NULL)
		abort();
	/* The new label keeps the letter that the kernel shows for gpt0. */
	CHECK(d->part['i' - 'a'].letter == 'i' &&
	    d->part['i' - 'a'].origin == DT_FROM_OUTER &&
	    d->part['i' - 'a'].fstype == FS_MSDOS);
	CHECK(strlen(d->duid) == 16 && strlen(d->diskguid) == 36 &&
	    strlen(d->outer[0].guid) == 36);
	CHECK(write_read(d, got) == 0);
	CHECK(dt_tables_equal(d, got, why, sizeof(why)) == 1);
	if (why[0] != '\0')
		printf("  why: %s\n", why);
	CHECK(got->nwarn == 0);
	CHECK(strcmp(got->outer[1].name, "Open BSD") == 0 &&
	    got->outer[0].active == 1 && got->outer[0].attrs == 4);
	CHECK(got->part['i' - 'a'].letter == 'i');
	/* A difference is named. */
	got->part[0].size++;
	CHECK(dt_tables_equal(d, got, why, sizeof(why)) == 0 &&
	    strcmp(why, "partition a changed") == 0);
	got->part[0].size--;
	dt_strlcpy(got->outer[0].name, "X", sizeof(got->outer[0].name));
	CHECK(dt_tables_equal(d, got, why, sizeof(why)) == 0 &&
	    strcmp(why, "GPT entry 0 changed") == 0);
	free(d);
	free(got);
}

static void
test_write_mbr(void)
{
	static const char *const q[] = { "init mbr",
	    "create mbr0 size=8M type=msdata active=yes",
	    "create mbr1 size=rest type=openbsd", "create a size=4M fs=none",
	    NULL };
	struct dt_disk *d = build(65536, q), *got = malloc(sizeof(*got));
	struct disklabel l;
	char why[256] = "", text[4096];

	if (got == NULL)
		abort();
	CHECK(write_read(d, got) == 0);
	CHECK(dt_tables_equal(d, got, why, sizeof(why)) == 1);
	if (why[0] != '\0')
		printf("  why: %s\n", why);
	CHECK(got->table == DT_TAB_MBR && got->nouter == 2 &&
	    got->outer[0].active && got->outer[0].mbrtype == 0x0c);
	/* A label as disklabel(8) prints it. */
	dt_label_default(d, &l);
	dt_label_fill(d, &l);
	dt_label_text(&l, "/dev/rvnd0c", text, sizeof(text));
	CHECK(strstr(text, "total sectors: 65536\n") != NULL);
	CHECK(strstr(text, "  a:             8192            18432  4.2BSD"
	    "   2048 16384     1\n") != NULL);
	CHECK(strstr(text, "  i:            16384             2048   MSDOS\n")
	    != NULL);
	free(d);
	free(got);
}

/* A format or check of an entry gives it a letter, when there is a label. */
static void
test_entry_letter(void)
{
	static const char *const q[] = { "init gpt",
	    "create gpt0 size=8M type=openbsd", "create a size=4M fs=none",
	    "create gpt1 size=8M type=msdata", NULL };
	struct dt_disk *d = build(131072, q);
	char err[256];

	CHECK(d->part['i' - 'a'].letter == 0);
	CHECK(try_op(d, "format gpt1 fs=fat16", err, sizeof(err)) == 0);
	CHECK(d->part['i' - 'a'].letter == 'i' &&
	    d->part['i' - 'a'].origin == DT_FROM_OUTER &&
	    d->part['i' - 'a'].plan == DT_PLAN_NEW);
	CHECK(try_op(d, "check gpt1", err, sizeof(err)) == 0);
	CHECK(d->part['j' - 'a'].letter == 0);
	free(d);
}

/* On MBR, type=msdata gives 0E with fat16, 0C with fat32 or none. */
static void
test_msdata_type(void)
{
	static const char *const q16[] = { "init mbr",
	    "create mbr0 size=8M type=msdata fs=fat16", NULL };
	static const char *const q32[] = { "init mbr",
	    "create mbr0 size=40M type=msdata fs=fat32", NULL };
	static const char *const q0[] = { "init mbr",
	    "create mbr0 size=8M type=msdata", NULL };
	struct dt_disk *d;

	d = build(131072, q16);
	CHECK(d->outer[0].mbrtype == 0x0e);
	free(d);
	d = build(131072, q32);
	CHECK(d->outer[0].mbrtype == 0x0c);
	free(d);
	d = build(131072, q0);
	CHECK(d->outer[0].mbrtype == 0x0c);
	free(d);
}

/*
 * ext2 and FAT are refused where the disklabel sector would be inside
 * them; a new 4.2BSD partition gets the FFS fields of disklabel(8).
 */
static void
test_label_inside(void)
{
	static const char *const q[] = { "init gpt",
	    "create gpt0 size=rest type=openbsd", NULL };
	struct dt_disk *d = build(131072, q);
	struct disklabel l;
	char err[256];

	CHECK(try_op(d, "create a size=8M at=2048 fs=fat16", err,
	    sizeof(err)) == -1 &&
	    strstr(err, "the disklabel is in sector 2049, inside a") != NULL &&
	    strstr(err, "start a at 4096 or later") != NULL);
	CHECK(try_op(d, "create a size=8M at=2048 fs=ext2", err, sizeof(err)) ==
	    -1);
	/* With no at=, ext2 and FAT start after the disklabel (Phase 11). */
	CHECK(try_op(d, "create a size=8M fs=fat16", err, sizeof(err)) == 0 &&
	    d->part[0].off == 4096);
	CHECK(try_op(d, "delete a", err, sizeof(err)) == 0);
	CHECK(try_op(d, "create a size=8M fs=ext2", err, sizeof(err)) == 0 &&
	    d->part[0].off == 4096);
	CHECK(try_op(d, "delete a", err, sizeof(err)) == 0);
	/* FFS leaves the disklabel alone: it starts at the area's start. */
	CHECK(try_op(d, "create a size=8M", err, sizeof(err)) == 0 &&
	    d->part[0].off == 2048);
	CHECK(d->part[0].fragblock == DISKLABELV1_FFS_FRAGBLOCK(2048, 8) &&
	    d->part[0].cpg == 1);
	CHECK(try_op(d, "format a fs=ext2", err, sizeof(err)) == -1 &&
	    strstr(err, "inside a") != NULL);
	CHECK(try_op(d, "create d size=8M fs=ext2", err, sizeof(err)) == 0);
	CHECK(try_op(d, "create e size=8M fs=none", err, sizeof(err)) == 0);
	CHECK(d->part[4].fragblock == DISKLABELV1_FFS_FRAGBLOCK(2048, 8));
	CHECK(try_op(d, "create f size=8M fstype=swap", err, sizeof(err)) ==
	    0);
	CHECK(d->part[5].fragblock == 0);
	dt_label_default(d, &l);
	dt_label_fill(d, &l);
	CHECK(l.d_partitions[0].p_fragblock ==
	    DISKLABELV1_FFS_FRAGBLOCK(2048, 8) && l.d_partitions[0].p_cpg == 1);
	free(d);
}

/* check refuses a filesystem that is larger than its partition. */
static void
test_check_toobig(void)
{
	static const char *const q[] = { "init gpt",
	    "create gpt0 size=rest type=openbsd", "create a size=8M", NULL };
	struct dt_disk *d = build(131072, q);
	char err[256];

	d->part[0].plan = 0;
	d->part[0].fs.kind = DT_FS_EXT2;
	dt_strlcpy(d->part[0].fs.problem, DT_FS_TOOBIG,
	    sizeof(d->part[0].fs.problem));
	CHECK(try_op(d, "check a repair=yes", err, sizeof(err)) == -1 &&
	    strstr(err, "repair would write there") != NULL);
	CHECK(try_op(d, "check a", err, sizeof(err)) == -1 &&
	    strstr(err, "past the end") != NULL);
	d->part[0].fs.problem[0] = '\0';
	CHECK(try_op(d, "check a", err, sizeof(err)) == 0);
	free(d);
}

/* The cluster sizes that newfs_msdos is given. */
static void
test_fat_spc(void)
{
	char err[128];

	CHECK(dt_fat_spc(DT_FS_FAT16, 4000, 512, err, sizeof(err)) == -1 &&
	    strstr(err, "too small for FAT16") != NULL);
	CHECK(dt_fat_spc(DT_FS_FAT16, 6144, 512, err, sizeof(err)) == 1);
	CHECK(dt_fat_spc(DT_FS_FAT16, 16384, 512, err, sizeof(err)) == 1);
	CHECK(dt_fat_spc(DT_FS_FAT16, 2097152, 512, err, sizeof(err)) == 64);
	CHECK(dt_fat_spc(DT_FS_FAT16, 8388608, 512, err, sizeof(err)) == -1 &&
	    strstr(err, "too large for FAT16") != NULL);
	CHECK(dt_fat_spc(DT_FS_FAT32, 65536, 512, err, sizeof(err)) == -1 &&
	    strstr(err, "too small for FAT32") != NULL);
	CHECK(dt_fat_spc(DT_FS_FAT32, 69632, 512, err, sizeof(err)) == 1);
	CHECK(dt_fat_spc(DT_FS_FAT32, 131072, 512, err, sizeof(err)) == 1);
	/* 3072 MB: the size where newfs_msdos's own choice fails (S1). */
	CHECK(dt_fat_spc(DT_FS_FAT32, 6291456, 512, err, sizeof(err)) == 8);
	CHECK(dt_fat_spc(DT_FS_FAT32, 786432, 4096, err, sizeof(err)) == 1);
	CHECK(dt_fat_spc(DT_FS_FAT32, 134217728, 512, err, sizeof(err)) ==
	    64);
	/* The limits in the messages are the real ones (test_fat.sh). */
	CHECK(dt_fat_spc(DT_FS_FAT16, 4096, 512, err, sizeof(err)) == -1 &&
	    strstr(err, "give 3M or more") != NULL);
	CHECK(dt_fat_spc(DT_FS_FAT16, 4192256, 512, err, sizeof(err)) == 64);
	CHECK(dt_fat_spc(DT_FS_FAT16, 4194304, 512, err, sizeof(err)) == -1 &&
	    strstr(err, "(2047M at most)") != NULL);
	CHECK(dt_fat_spc(DT_FS_FAT32, 67584, 512, err, sizeof(err)) == 1);
	CHECK(dt_fat_spc(DT_FS_FAT32, 65536, 512, err, sizeof(err)) == -1 &&
	    strstr(err, "give 33M or more") != NULL);
	CHECK(dt_fat_spc(DT_FS_FAT32, 32768, 4096, err, sizeof(err)) == -1 &&
	    strstr(err, "give 257M or more") != NULL);
	/*
	 * The FAT sizes for -a: newfs_msdos picks 1008 and 6132 here, a
	 * cluster or two short, and fsck_msdos fails (test_fat.sh).
	 */
	CHECK(dt_fat_size(DT_FS_FAT32, 131072, 512, 1) == 1009);
	CHECK(dt_fat_size(DT_FS_FAT32, 6291456, 512, 8) == 6133);
	CHECK(dt_fat_size(DT_FS_FAT16, 262144, 512, 4) == 256);
}

/* A GPT entry and the letter that the label keeps for it. */
static void
test_op_outer(void)
{
	struct dt_disk *d = new_disk(100000, 20000, 100000);
	char err[256];

	d->table = DT_TAB_GPT;
	d->gpt_first = 34;
	d->gpt_last = 99966;
	set_outer(d, 0, 0, 0, 2048, 10000);
	dt_strlcpy(d->outer[0].type, "C12A7328-F81F-11D2-BA4B-00A0C93EC93B",
	    sizeof(d->outer[0].type));
	set_outer(d, 1, 1, 0, 20000, 79966);
	d->outer[1].openbsd = 1;
	d->obsd = 1;
	add_part(d, 'a', 20480, 10000, FS_BSDFFS)->use = DT_USE_MOUNTED;
	add_part(d, 'i', 2048, 10000, FS_MSDOS);
	dt_disk_check(d);
	CHECK(try_op(d, "delete i", err, sizeof(err)) == -1 &&
	    strstr(err, "GPT 0") != NULL);
	CHECK(try_op(d, "format i fs=fat32", err, sizeof(err)) == -1);
	CHECK(try_op(d, "delete gpt1", err, sizeof(err)) == -1 &&
	    strstr(err, "still holds a") != NULL);
	CHECK(try_op(d, "type gpt0 type=openbsd", err, sizeof(err)) == -1);
	CHECK(try_op(d, "flags gpt0 active=yes", err, sizeof(err)) == -1);
	CHECK(try_op(d, "flags gpt0 name=ESP bootable=yes", err,
	    sizeof(err)) == 0);
	CHECK(strcmp(d->outer[0].name, "ESP") == 0 && d->outer[0].attrs == 4);
	CHECK(try_op(d, "format gpt0 fs=fat32 label=EFISYS", err,
	    sizeof(err)) == -1 && strstr(err, "too small") != NULL);
	CHECK(try_op(d, "format gpt0 fs=fat16 label=EFISYS", err,
	    sizeof(err)) == 0);
	CHECK(d->outerfs[0].kind == DT_FS_FAT16);
	CHECK(try_op(d, "delete gpt0", err, sizeof(err)) == 0);
	CHECK(d->nouter == 1 && d->obsd == 0 && d->part['i' - 'a'].letter ==
	    0);
	CHECK(try_op(d, "create gpt0 size=rest type=efi", err, sizeof(err)) ==
	    0);
	CHECK(d->nouter == 2 && d->outer[1].start == 2048 &&
	    d->outer[1].size == 20000 - 2048);
	free(d);
}

/* The queue: a failed line changes nothing; undo replays the rest. */
static void
test_queue(void)
{
	struct dt_disk *base = ops_disk(), *pv = malloc(sizeof(*pv));
	struct dt_queue *q = malloc(sizeof(*q));
	char err[256];

	if (pv == NULL || q == NULL)
		abort();
	*pv = *base;
	dt_queue_init(q, base);
	CHECK(dt_queue_add(q, "create a size=1M", pv, err, sizeof(err)) == 1);
	CHECK(dt_queue_add(q, "create b size=2M", pv, err, sizeof(err)) == 1);
	CHECK(dt_queue_add(q, "create b size=2M", pv, err, sizeof(err)) == -1);
	CHECK(q->n == 2 && pv->part[1].letter == 'b');
	CHECK(dt_queue_add(q, "delete a", pv, err, sizeof(err)) == 1);
	CHECK(dt_queue_add(q, "create a size=1M fs=swap", pv, err,
	    sizeof(err)) == 1);
	CHECK(pv->part[0].fstype == FS_SWAP);
	q->n--;
	CHECK(dt_queue_preview(q, pv) == 0);
	CHECK(pv->part[0].letter == 0 && pv->part[1].letter == 'b');
	q->n = 0;
	CHECK(dt_queue_preview(q, pv) == 0);
	CHECK(!pv->haslabel);
	free(pv);
	free(q);
	free(base);
}

/*
 * A refresh checks the queue again on the disk as read again: it keeps
 * the operations before the first one that fails (Phase 10).
 */
static void
test_queue_replay(void)
{
	struct dt_disk *base = ops_disk(), *now = ops_disk();
	struct dt_disk *pv = malloc(sizeof(*pv));
	struct dt_queue *q = malloc(sizeof(*q));
	char err[256];

	if (pv == NULL || q == NULL)
		abort();
	*pv = *base;
	dt_queue_init(q, base);
	CHECK(dt_queue_add(q, "create a size=1M", pv, err, sizeof(err)) == 1);
	CHECK(dt_queue_add(q, "create b size=2M", pv, err, sizeof(err)) == 1);
	CHECK(dt_queue_add(q, "create d size=1M", pv, err, sizeof(err)) == 1);
	/* The same disk: all three stay. */
	CHECK(dt_queue_replay(q, base, pv, err, sizeof(err)) == 3);
	CHECK(q->n == 3 && err[0] == '\0' && pv->part[3].letter == 'd');
	/* Someone made b under the screen: create b fails, and d goes too. */
	CHECK(try_op(now, "create b size=4M", err, sizeof(err)) == 0);
	CHECK(dt_queue_replay(q, now, pv, err, sizeof(err)) == 1);
	CHECK(q->n == 1 && q->base == now && err[0] != '\0');
	CHECK(strcmp(q->op[0].text, "create a size=1M") == 0);
	CHECK(pv->part[0].letter == 'a' && pv->part[1].letter == 'b' &&
	    pv->part[1].size == 8192 && pv->part[3].letter == 0);
	free(pv);
	free(q);
	free(base);
	free(now);
}

/* relabel (Phase 10): FAT and ext2 only, not in use, the tool there. */
static void
test_relabel(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	char err[256];

	add_part(d, 'a', 64, 20000, FS_MSDOS);
	add_part(d, 'd', 20064, 20000, FS_EXT2FS);
	add_part(d, 'e', 40064, 20000, FS_BSDFFS);
	d->part[0].fs.kind = DT_FS_FAT12;
	d->part[3].fs.kind = DT_FS_EXT2;
	d->part[4].fs.kind = DT_FS_FFS2;
	d->image = 1;
	dt_disk_check(d);
	CHECK(try_op(d, "relabel a label=DATA", err, sizeof(err)) == 0);
	CHECK(strcmp(d->part[0].fs.label, "DATA") == 0 &&
	    (d->part[0].plan & DT_PLAN_RELABEL));
	CHECK(try_op(d, "relabel a label=ABCDEFGHIJKL", err, sizeof(err)) ==
	    -1 && strstr(err, "11 characters") != NULL);
	CHECK(try_op(d, "relabel a label=caf\xe9", err, sizeof(err)) == -1 &&
	    strstr(err, "ASCII") != NULL);
	CHECK(try_op(d, "relabel a label=\"\"", err, sizeof(err)) == 0 &&
	    d->part[0].fs.label[0] == '\0');
	CHECK(try_op(d, "relabel d label=0123456789abcdef", err,
	    sizeof(err)) == 0);
	CHECK(try_op(d, "relabel d label=0123456789abcdefg", err,
	    sizeof(err)) == -1 && strstr(err, "16 characters") != NULL);
	CHECK(try_op(d, "relabel e label=x", err, sizeof(err)) == -1 &&
	    strstr(err, "only FAT and ext2") != NULL);
	CHECK(try_op(d, "relabel a", err, sizeof(err)) == -1 &&
	    strstr(err, "needs label=") != NULL);
	CHECK(try_op(d, "relabel c label=x", err, sizeof(err)) == -1);
	/* Mounted: refused, as for format (rule 4). */
	d->part[0].use = DT_USE_MOUNTED;
	CHECK(try_op(d, "relabel a label=X", err, sizeof(err)) == -1 &&
	    strstr(err, "is mounted") != NULL);
	d->part[0].use = 0;
	/* A disk, not an image: the tool must be there (D17). */
	d->image = 0;
	CHECK(try_op(d, "relabel d label=x", err, sizeof(err)) == -1 &&
	    strstr(err, "install the e2fsprogs package") != NULL);
	free(d);
}

/*
 * uuid (Phase 12): ext2 and FAT only, never ext3 or ext4 (D35), not with
 * checksums that use the UUID (D30), not in use, the tool there.
 */
static void
test_uuid(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	struct dt_op op;
	char err[256];

	add_part(d, 'a', 64, 20000, FS_MSDOS);
	add_part(d, 'd', 20064, 20000, FS_EXT2FS);
	add_part(d, 'e', 40064, 20000, FS_BSDFFS);
	add_part(d, 'f', 60064, 20000, FS_EXT2FS);
	d->part[0].fs.kind = DT_FS_FAT16;
	dt_strlcpy(d->part[0].fs.label, "DATA", sizeof(d->part[0].fs.label));
	dt_strlcpy(d->part[0].fs.uuid, "1234-ABCD", sizeof(d->part[0].fs.uuid));
	d->part[3].fs.kind = DT_FS_EXT2;
	d->part[4].fs.kind = DT_FS_FFS2;
	d->part[5].fs.kind = DT_FS_EXT4;
	d->image = 1;
	dt_disk_check(d);
	CHECK(dt_op_parse("uuid a new", &op, err, sizeof(err)) == 1 &&
	    op.kind == DT_OP_UUID && op.letter == 'a');
	CHECK(dt_op_parse("uuid a", &op, err, sizeof(err)) == -1 &&
	    strstr(err, "uuid needs new") != NULL);
	CHECK(dt_op_parse("uuid a new x=1", &op, err, sizeof(err)) == -1);
	CHECK(try_op(d, "uuid a new", err, sizeof(err)) == 0);
	CHECK(strcmp(d->part[0].fs.uuid, "new") == 0 &&
	    strcmp(d->part[0].fs.label, "DATA") == 0 &&
	    (d->part[0].plan & DT_PLAN_UUID));
	CHECK(try_op(d, "uuid d new", err, sizeof(err)) == 0);
	CHECK(try_op(d, "uuid e new", err, sizeof(err)) == -1 &&
	    strstr(err, "only ext2 and FAT") != NULL);
	CHECK(try_op(d, "uuid f new", err, sizeof(err)) == -1 &&
	    strstr(err, "OpenBSD does not support ext4") != NULL);
	d->part[5].fs.kind = DT_FS_EXT3;
	CHECK(try_op(d, "uuid f new", err, sizeof(err)) == -1 &&
	    strstr(err, "OpenBSD does not support ext3") != NULL);
	/* D30: checksums that use the UUID; the seed keeps them as they are. */
	d->part[5].fs.kind = DT_FS_EXT2;
	d->part[5].fs.ext_rocompat = 0x400;
	CHECK(try_op(d, "uuid f new", err, sizeof(err)) == -1 &&
	    strstr(err, "metadata_csum") != NULL);
	d->part[5].fs.ext_incompat = 0x2000;
	CHECK(try_op(d, "uuid f new", err, sizeof(err)) == 0);
	d->part[5].fs.ext_rocompat = 0x10;
	d->part[5].fs.ext_incompat = 0;
	CHECK(try_op(d, "uuid f new", err, sizeof(err)) == -1 &&
	    strstr(err, "uninit_bg") != NULL);
	/* Mounted: refused (rule 4). */
	d->part[3].use = DT_USE_MOUNTED;
	CHECK(try_op(d, "uuid d new", err, sizeof(err)) == -1 &&
	    strstr(err, "is mounted") != NULL);
	d->part[3].use = 0;
	/* A disk, not an image: the tool must be there. */
	d->image = 0;
	CHECK(try_op(d, "uuid d new", err, sizeof(err)) == -1 &&
	    strstr(err, "install the e2fsprogs package") != NULL);
	free(d);
}

/*
 * recover (Phase 13): the rules of the operation, the model it makes, and
 * the lines that disktool find gives.
 */
static void
test_recover(void)
{
	struct dt_disk *d = ops_disk();
	struct dt_finds *fd = calloc(1, sizeof(*fd));
	struct dt_op op;
	char err[256], lines[4][DT_INFOLEN];

	if (fd == NULL)
		abort();
	CHECK(dt_op_parse("recover b at=100 size=200 found=ffs2", &op, err,
	    sizeof(err)) == 1 && op.kind == DT_OP_RECOVER &&
	    op.found == DT_FS_FFS2);
	CHECK(dt_op_parse("recover b at=100 size=200", &op, err,
	    sizeof(err)) == -1 && strstr(err, "needs at=, size= and found=") !=
	    NULL);
	CHECK(dt_op_parse("recover b at=100 size=200 found=ntfs", &op, err,
	    sizeof(err)) == -1 && strstr(err, "found=ntfs: give") != NULL);
	CHECK(dt_op_parse("recover b at=100 size=200 found=ffs2 type=linux",
	    &op, err, sizeof(err)) == -1 && strstr(err, "are for MBR and GPT")
	    != NULL);
	CHECK(dt_op_parse("recover b at=100 size=200 found=disklabel", &op,
	    err, sizeof(err)) == -1 && strstr(err, "give mbrN or gptN") !=
	    NULL);
	CHECK(dt_op_parse("recover mbr0 at=100 size=200 found=ffs1", &op,
	    err, sizeof(err)) == -1 && strstr(err, "an FFS goes in a "
	    "disklabel partition") != NULL);

	/* A letter in the OpenBSD entry, which has no disklabel yet. */
	CHECK(try_op(d, "recover b at=2048 size=65536 found=ffs2", err,
	    sizeof(err)) == 0);
	CHECK(d->haslabel && d->part[1].letter == 'b' &&
	    d->part[1].off == 2048 && d->part[1].size == 65536 &&
	    d->part[1].fstype == FS_BSDFFS && d->part[1].fs.kind == DT_FS_FFS2 &&
	    (d->part[1].plan & DT_PLAN_RECOVER) &&
	    !(d->part[1].plan & DT_PLAN_FORMAT));
	CHECK(try_op(d, "recover d at=2048 size=100 found=ext2", err,
	    sizeof(err)) == -1 && strstr(err, "not in free space") != NULL);
	free(d);

	/* No table, the disklabel in sector 1, an OpenBSD area to 50000. */
	d = new_disk(100000, 0, 50000);
	d->table = DT_TAB_NONE;
	d->labelsect = 1;
	dt_disk_check(d);
	CHECK(try_op(d, "recover d at=0 size=1000 found=ext2", err,
	    sizeof(err)) == -1 && strstr(err, "the disklabel is in sector 1, "
	    "inside the ext2") != NULL);
	CHECK(try_op(d, "recover d at=60000 size=1000 found=ext2", err,
	    sizeof(err)) == -1 && strstr(err, "outside the OpenBSD area (0 "
	    "to 49999): recover it as an MBR or GPT entry") != NULL);
	CHECK(try_op(d, "recover d at=0 size=1000 found=ffs2", err,
	    sizeof(err)) == 0);
	free(d);

	/* An MBR with no OpenBSD entry: entries, and a disklabel that waits. */
	d = ops_disk();
	d->nouter = 0;
	d->obsd = -1;
	dt_disk_check(d);
	CHECK(try_op(d, "recover a at=2048 size=1000 found=ffs2", err,
	    sizeof(err)) == -1 && strstr(err, "no OpenBSD partition") != NULL);
	CHECK(try_op(d, "recover mbr0 at=2048 size=81920 found=fat32", err,
	    sizeof(err)) == 0);
	CHECK(d->nouter == 1 && d->outer[0].mbrtype == 0x0c &&
	    d->outerfs[0].kind == DT_FS_FAT32 &&
	    (d->outer[0].plan & DT_PLAN_RECOVER));
	CHECK(try_op(d, "recover mbr1 at=83968 size=100000 found=disklabel",
	    err, sizeof(err)) == 0);
	CHECK(d->nouter == 2 && d->outer[1].mbrtype == 0xa6 && d->obsd == 1 &&
	    d->labelback && !d->haslabel);
	CHECK(try_op(d, "create a size=1M", err, sizeof(err)) == -1 &&
	    strstr(err, "shows after Apply") != NULL);
	CHECK(try_op(d, "recover a at=90000 size=1000 found=ffs2", err,
	    sizeof(err)) == -1 && strstr(err, "shows after Apply") != NULL);
	CHECK(try_op(d, "recover mbr2 at=200000 size=1000 found=disklabel",
	    err, sizeof(err)) == -1 && strstr(err, "OpenBSD partition "
	    "already") != NULL);
	CHECK(try_op(d, "delete mbr1", err, sizeof(err)) == 0 &&
	    !d->labelback);
	CHECK(try_op(d, "recover mbr1 at=83968 size=1000 found=ext4", err,
	    sizeof(err)) == 0 && d->outer[1].mbrtype == 0x83 &&
	    d->outerfs[1].kind == DT_FS_EXT4);

	/* The lines of find: a letter that skips c; an entry; a GPT. */
	free(d);
	d = ops_disk();
	fd->n = 3;
	fd->f[0].kind = DT_FOUND_FS;
	fd->f[0].fs = DT_FS_FFS1;
	fd->f[0].start = 4096;
	fd->f[0].size = 2048;
	fd->f[1] = fd->f[0];
	fd->f[1].fs = DT_FS_NTFS;
	fd->f[2].kind = DT_FOUND_GPT;
	fd->f[2].start = 1;
	fd->ngpt = 2;
	fd->gpt[0].index = 0;
	fd->gpt[0].start = 64;
	fd->gpt[0].size = 1000;
	dt_strlcpy(fd->gpt[0].type, "C12A7328-F81F-11D2-BA4B-00A0C93EC93B",
	    sizeof(fd->gpt[0].type));
	dt_strlcpy(fd->gpt[0].name, "EFI", sizeof(fd->gpt[0].name));
	fd->gptfs[0] = DT_FS_FAT32;
	fd->gpt[1].index = 3;
	fd->gpt[1].start = 2048;
	fd->gpt[1].size = 1000;
	dt_strlcpy(fd->gpt[1].type, "0657FD6D-A4AB-43C4-84E5-0933C84B4F4F",
	    sizeof(fd->gpt[1].type));
	fd->gptfs[1] = DT_FS_NONE;
	CHECK(try_op(d, "recover a at=64 size=1000 found=ffs2", err,
	    sizeof(err)) == 0);
	CHECK(try_op(d, "create b size=1000", err, sizeof(err)) == 0);
	CHECK(dt_recover_lines(d, fd, 0, lines, 4) == 1 &&
	    strcmp(lines[0], "recover d at=4096 size=2048 found=ffs1") == 0);
	CHECK(dt_recover_lines(d, fd, 1, lines, 4) == -1 &&
	    strcmp(lines[0], "disktool does not recover ntfs") == 0);
	CHECK(dt_recover_lines(d, fd, 2, lines, 4) == 3 &&
	    strcmp(lines[0], "init gpt") == 0 &&
	    strcmp(lines[1], "recover gpt0 at=64 size=1000 found=fat32 "
	    "type=efi name=\"EFI\"") == 0 &&
	    strcmp(lines[2], "create gpt3 at=2048 size=1000 type=swap") == 0);
	CHECK(dt_recover_lines(d, fd, 2, lines, 2) == -1);
	fd->f[0].start = 64;
	CHECK(dt_found_held(d, &fd->f[0]) && !dt_found_held(d, &fd->f[2]));
	d->table = DT_TAB_GPT;
	CHECK(dt_found_held(d, &fd->f[2]));
	d->table = DT_TAB_MBR;
	fd->f[0].why[0] = 'x';
	CHECK(dt_recover_lines(d, fd, 0, lines, 4) == -1 &&
	    strcmp(lines[0], "x") == 0);
	free(fd);
	free(d);
}

static int
stop_find(uint64_t done, uint64_t total, int found, void *arg)
{
	(void)done;
	(void)total;
	(void)found;
	(void)arg;
	return 1;
}

/*
 * The quick search (Phase 13) on a small image: an ext2 superblock on a
 * 1 MiB boundary is found, the copy of a block group is not; a disklabel
 * with the right checksum is found, one with a wrong checksum is not.
 */
static void
test_find(void)
{
	char path[] = "/tmp/disktool-unit.XXXXXXXXXX", err[256];
	struct dt_disk *d = calloc(1, sizeof(*d));
	struct dt_finds *fd = calloc(1, sizeof(*fd));
	struct disklabel l;
	struct dt_src s;
	uint8_t sb[1024], sect[512];
	int fd0;

	if (d == NULL || fd == NULL)
		abort();
	if ((fd0 = mkstemp(path)) == -1 || ftruncate(fd0, 16 << 20) == -1)
		abort();
	/* ext2: 4096 blocks of 1K, all in one group. */
	memset(sb, 0, sizeof(sb));
	sb[0] = 64;				/* inodes */
	sb[5] = 0x10;				/* 4096 blocks */
	sb[20] = 1;				/* first data block */
	sb[33] = 0x20;				/* 8192 blocks per group */
	sb[56] = 0x53;
	sb[57] = 0xef;
	sb[58] = 1;				/* clean */
	if (pwrite(fd0, sb, sizeof(sb), (2 << 20) + 1024) != sizeof(sb))
		abort();
	sb[90] = 1;				/* a copy: group 1 */
	if (pwrite(fd0, sb, sizeof(sb), (4 << 20) + 1024) != sizeof(sb))
		abort();
	/* Disklabels for the areas from 8M and from 12M, one with a bad sum. */
	d->secsize = 512;
	d->nsect = 32768;
	dt_label_default(d, &l);
	DL_SETBSTART(&l, 16384);
	DL_SETBEND(&l, 20480);
	l.d_npartitions = MAXPARTITIONS;
	DL_SETPOFFSET(&l.d_partitions[0], 16384);
	DL_SETPSIZE(&l.d_partitions[0], 1000);
	l.d_partitions[0].p_fstype = FS_BSDFFS;
	dt_label_checksum(&l);
	memset(sect, 0, sizeof(sect));
	dt_label_sector(&l, sect, 512);
	if (pwrite(fd0, sect, 512, (off_t)16385 * 512) != 512)
		abort();
	DL_SETBSTART(&l, 24576);
	DL_SETBEND(&l, 28672);
	dt_label_checksum(&l);
	l.d_checksum ^= 1;
	dt_label_sector(&l, sect, 512);
	if (pwrite(fd0, sect, 512, (off_t)24577 * 512) != 512)
		abort();
	close(fd0);

	if (dt_open_image(path, 512, &s, err, sizeof(err)) == -1) {
		printf("test_find: %s\n", err);
		abort();
	}
	CHECK(dt_disk_read(&s, d) == 0);
	dt_disk_check(d);
	CHECK(dt_find(&s, d, 0, NULL, NULL, fd) == 2);
	CHECK(fd->f[0].kind == DT_FOUND_FS && fd->f[0].fs == DT_FS_EXT2 &&
	    fd->f[0].start == 4096 && fd->f[0].size == 8192 &&
	    fd->f[0].why[0] == '\0');
	CHECK(fd->f[1].kind == DT_FOUND_LABEL && fd->f[1].start == 16384 &&
	    fd->f[1].size == 4096 && strstr(fd->f[1].text, "1 letter,") !=
	    NULL);
	/* 16M: 16 places on the boundaries, and the start of the space. */
	CHECK(fd->looked == 32768 && fd->places == 16);
	/* The callback stops the search after the first place. */
	CHECK(dt_find(&s, d, 1, stop_find, NULL, fd) == 0 && fd->stopped &&
	    fd->places == 1);
	dt_close(&s);
	unlink(path);
	free(fd);
	free(d);
}

/*
 * duid (Phase 10): a new DUID is not 0 and not one of a disk of the
 * system, nothing of the disk is in use (D19), and the fstab rewrite
 * changes only the lines that name the disk by its DUID.
 */
static void
test_duid(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	struct dt_op op;
	char err[256], duid[17], out[512];
	int i, ok = 1;
	const char *fstab =
	    "# 1111111111111111.a in a comment\n"
	    "1111111111111111.a / ffs rw 1 1\n"
	    "1111111111111111.d\t/home ffs rw,nodev 1 2\n"
	    "2222222222222222.a /mnt ffs rw 0 0\n"
	    "/dev/sd1e /data ffs rw 1 2\n"
	    "1111111111111111.ab /x ffs rw 0 0\n"
	    "1111111111111111 /y ffs rw 0 0\n"
	    "1111111111111111.e none swap sw";
	const char *want =
	    "# 1111111111111111.a in a comment\n"
	    "abcdef0123456789.a / ffs rw 1 1\n"
	    "abcdef0123456789.d\t/home ffs rw,nodev 1 2\n"
	    "2222222222222222.a /mnt ffs rw 0 0\n"
	    "/dev/sd1e /data ffs rw 1 2\n"
	    "1111111111111111.ab /x ffs rw 0 0\n"
	    "1111111111111111 /y ffs rw 0 0\n"
	    "abcdef0123456789.e none swap sw";

	dt_set_duids("sd0:1111111111111111,cd0:,sd1:2222222222222222,sd2:");
	for (i = 0; i < 200; i++)
		if (dt_new_duid(duid, sizeof(duid)) == -1 ||
		    strlen(duid) != 16 || strcmp(duid, "0000000000000000") == 0 ||
		    strcmp(duid, "1111111111111111") == 0 ||
		    strcmp(duid, "2222222222222222") == 0)
			ok = 0;
	CHECK(ok);
	dt_strlcpy(d->duid, "1111111111111111", sizeof(d->duid));
	add_part(d, 'a', 64, 20000, FS_BSDFFS);
	dt_disk_check(d);
	CHECK(try_op(d, "duid 2222222222222222", err, sizeof(err)) == -1 &&
	    strstr(err, "a disk of this system") != NULL);
	CHECK(try_op(d, "duid 0000000000000000", err, sizeof(err)) == -1 &&
	    strstr(err, "not 0") != NULL);
	CHECK(try_op(d, "duid 1111111111111111", err, sizeof(err)) == -1 &&
	    strstr(err, "the DUID now") != NULL);
	CHECK(try_op(d, "duid 12345", err, sizeof(err)) == -1 &&
	    strstr(err, "is not a DUID") != NULL);
	CHECK(try_op(d, "duid abcdef0123456789 fstab=maybe", err,
	    sizeof(err)) == -1 && strstr(err, "fstab= takes") != NULL);
	d->part[0].use = DT_USE_MOUNTED;
	CHECK(try_op(d, "duid abcdef0123456789", err, sizeof(err)) == -1 &&
	    strstr(err, "nothing in use") != NULL);
	d->part[0].use = 0;
	CHECK(try_op(d, "duid ABCDEF0123456789", err, sizeof(err)) == 0 &&
	    strcmp(d->duid, "abcdef0123456789") == 0);
	/* "new": the text has the DUID that Apply writes. */
	CHECK(dt_op_parse("duid new fstab=no", &op, err, sizeof(err)) == 1 &&
	    op.nofstab && strlen(op.text) == 30 &&
	    strncmp(op.text + 5, op.newduid, 16) == 0);
	d->haslabel = 0;
	CHECK(try_op(d, "duid new", err, sizeof(err)) == -1 &&
	    strstr(err, "no disklabel") != NULL);
	CHECK(dt_fstab_duid(fstab, "1111111111111111", "abcdef0123456789",
	    out, sizeof(out)) == 3 && strcmp(out, want) == 0);
	CHECK(dt_fstab_duid(fstab, "1111111111111111", "abcdef0123456789",
	    out, 40) == -1);
	dt_set_duids("");
	free(d);
}

/* Mount and unmount now (Phase 10, D16): what the screen refuses. */
/* watch.c: the lists of hw.disknames, and the watcher's pipe (D23). */
static void
test_watch(void)
{
	struct dt_dname l[8];
	char out[128];
	int fd[2], n;

	n = dt_dnames_parse("sd0:3a7c19e0b5d24f68,sd1:,cd0:,rd0:,fd0:,"
	    "vnd0:0123456789abcdef\n", l, 8);
	CHECK(n == 3);
	CHECK(strcmp(l[0].name, "sd0") == 0 &&
	    strcmp(l[0].duid, "3a7c19e0b5d24f68") == 0);
	CHECK(strcmp(l[1].name, "sd1") == 0 && l[1].duid[0] == '\0');
	CHECK(strcmp(l[2].name, "vnd0") == 0);
	CHECK(dt_dnames_find(l, n, "vnd0") == 2);
	CHECK(dt_dnames_find(l, n, "sd2") == -1);
	CHECK(dt_dnames_find(l, n, "cd0") == -1);
	CHECK(dt_dnames_parse("", l, 8) == 0);
	CHECK(dt_dnames_parse("sd0:,sd1:,sd2:", l, 2) == 2);

	/* Two lists and half a third: the last whole one, then the rest */
	CHECK(pipe(fd) == 0);
	CHECK(fcntl(fd[0], F_SETFL, O_NONBLOCK) == 0);
	CHECK(dt_watch_read(fd[0], out, sizeof(out)) == 0);
	CHECK(write(fd[1], "sd0:,sd1:\nsd0:,sd1:,sd2:\nsd0:", 29) == 29);
	CHECK(dt_watch_read(fd[0], out, sizeof(out)) == 1);
	CHECK(strcmp(out, "sd0:,sd1:,sd2:") == 0);
	CHECK(dt_watch_read(fd[0], out, sizeof(out)) == 0);
	CHECK(write(fd[1], ",sd3:\n", 6) == 6);
	CHECK(dt_watch_read(fd[0], out, sizeof(out)) == 1);
	CHECK(strcmp(out, "sd0:,sd3:") == 0);
	/* The watcher is gone */
	close(fd[1]);
	CHECK(dt_watch_read(fd[0], out, sizeof(out)) == -1);
	close(fd[0]);
}

static void
test_now(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	struct dt_part *a, *b, *e;
	char why[256];

	a = add_part(d, 'a', 64, 20000, FS_BSDFFS);
	b = add_part(d, 'b', 20064, 20000, FS_SWAP);
	e = add_part(d, 'e', 40064, 20000, FS_BSDFFS);
	a->fs.kind = DT_FS_FFS2;
	CHECK(dt_now_refused(d, a, 0, why, sizeof(why)) == NULL);
	CHECK(dt_now_refused(d, b, 0, why, sizeof(why)) == NULL);
	CHECK(dt_now_refused(d, e, 0, why, sizeof(why)) != NULL &&
	    strstr(why, "no filesystem") != NULL);
	/* Not clean: read-only only. */
	dt_strlcpy(a->fs.problem, "not clean", sizeof(a->fs.problem));
	CHECK(dt_now_refused(d, a, 0, why, sizeof(why)) != NULL &&
	    strstr(why, "read-only") != NULL);
	CHECK(dt_now_refused(d, a, 1, why, sizeof(why)) == NULL);
	/* Mounted: unmount, but not /, /usr or /var. */
	a->use = DT_USE_MOUNTED;
	dt_strlcpy(a->mount, "/home", sizeof(a->mount));
	CHECK(dt_now_refused(d, a, 0, why, sizeof(why)) == NULL);
	dt_strlcpy(a->mount, "/usr", sizeof(a->mount));
	CHECK(dt_now_refused(d, a, 0, why, sizeof(why)) != NULL &&
	    strstr(why, "needs /usr") != NULL);
	dt_strlcpy(a->mount, "/", sizeof(a->mount));
	CHECK(dt_now_refused(d, a, 0, why, sizeof(why)) != NULL);
	e->use = DT_USE_RAID;
	CHECK(dt_now_refused(d, e, 0, why, sizeof(why)) != NULL &&
	    strstr(why, "softraid chunk") != NULL);
	d->image = 1;
	CHECK(dt_now_refused(d, b, 0, why, sizeof(why)) != NULL &&
	    strstr(why, "vnconfig") != NULL);
	free(d);
}

/* The progress line: the output of the tools, as spike P1 saved it. */
static char prog_out[16][512];
static int prog_n;

static void
prog_emit(const char *line, void *arg)
{
	(void)arg;
	if (prog_n < 16)
		dt_strlcpy(prog_out[prog_n++], line, sizeof(prog_out[0]));
}

static void
prog_feed(struct dt_prog *p, const char *s)
{
	dt_prog_feed(p, s, strlen(s), prog_emit, NULL);
}

static void
test_progress(void)
{
	char *newfs[] = { "/sbin/newfs", "-O", "2", "/dev/rvnd3a", NULL };
	char *ext2[] = { "/sbin/newfs_ext2fs", "/dev/rvnd3a", NULL };
	char *fsck[] = { "/sbin/fsck_ffs", "-f", "-n", "/dev/rvnd3a", NULL };
	char *e2fsck[] = { "/usr/local/sbin/e2fsck", "-f", "-n", "/dev/vnd3a",
	    NULL };
	char *resize[] = { "/usr/local/sbin/resize2fs", "/dev/vnd3a", NULL };
	char *msdos[] = { "/sbin/newfs_msdos", "-F", "32", "/dev/rsd4i",
	    NULL };
	char *none[] = { "/bin/slow", NULL };
	struct dt_prog *p = malloc(sizeof(*p));
	char text[256], want[512];
	int i;

	if (p == NULL)
		abort();
	/* newfs: the backups as they come, one for each group. */
	dt_prog_init(p, newfs);
	prog_n = 0;
	prog_feed(p, "/dev/rvnd3a: 3072.0MB in 6291392 sectors of 512 bytes\n"
	    "16 cylinder groups of 202.50MB, 12960 blocks, 25920 inodes each\n"
	    "super-block backups (for fsck -b #) at:\n 1");
	prog_feed(p, "60, 414880,");
	prog_feed(p, " 829600,");
	dt_prog_text(p, 5, text, sizeof(text));
	CHECK(strcmp(text, "newfs /dev/rvnd3a: 3 of 16 cylinder groups, 5s") ==
	    0);
	CHECK(prog_n == 3 && strcmp(prog_out[1], "16 cylinder groups of "
	    "202.50MB, 12960 blocks, 25920 inodes each") == 0);
	dt_prog_flush(p, prog_emit, NULL);
	CHECK(prog_n == 4 && strcmp(prog_out[3], " 160, 414880, 829600,") ==
	    0);

	/* newfs_ext2fs: group 0 has no backup in the list. */
	dt_prog_init(p, ext2);
	prog_feed(p, "/dev/rvnd3a: 3071.9MB (6291392 sectors) block size 4096, "
	    "fragment size 4096\n\tusing 24 block groups of 128.0MB, 32768 "
	    "blks, 16384 inodes.\nsuper-block backups (for fsck_ext2fs -b #) "
	    "at:\n 32768,  65536,");
	dt_prog_text(p, 4, text, sizeof(text));
	CHECK(strcmp(text, "newfs_ext2fs /dev/rvnd3a: 3 of 24 block groups, "
	    "4s") == 0);

	/* fsck_ffs: the phase. */
	dt_prog_init(p, fsck);
	prog_feed(p, "** /dev/rvnd3a (NO WRITE)\n** File system is already "
	    "clean\n** Last Mounted on \n** Phase 1 - Check Blocks and Sizes\n"
	    "** Phase 2 - Check Pathnames\n");
	dt_prog_text(p, 65, text, sizeof(text));
	CHECK(strcmp(text, "fsck_ffs /dev/rvnd3a: phase 2 of 5, 1m 5s") == 0);

	/* e2fsck -C 0: the bar between ^A and ^B does not show. */
	dt_prog_init(p, e2fsck);
	prog_n = 0;
	prog_feed(p, "e2fsck 1.47.3 (8-Jul-2025)\nPass 1: Checking inodes, "
	    "blocks, and sizes\n\001/dev/vnd3a: |==          \n  2.9%  \002");
	prog_feed(p, "\001/dev/vnd3a: |=============        / 23.3%   \002");
	dt_prog_text(p, 3, text, sizeof(text));
	CHECK(strcmp(text, "e2fsck /dev/vnd3a: pass 1 of 5, 23%, 3s") == 0);
	prog_feed(p, "\001                    \002Pass 2: Checking directory "
	    "structure\n");
	CHECK(prog_n == 3 && strcmp(prog_out[2], "Pass 2: Checking directory "
	    "structure") == 0);
	dt_prog_text(p, 3, text, sizeof(text));
	CHECK(strcmp(text, "e2fsck /dev/vnd3a: pass 2 of 5, 23%, 3s") == 0);

	/* resize2fs -p: 40 X for each pass, over the dashes. */
	dt_prog_init(p, resize);
	prog_n = 0;
	prog_feed(p, "resize2fs 1.47.3 (8-Jul-2025)\nResizing the filesystem on "
	    "/dev/vnd3a to 786424 (4k) blocks.\nBegin pass 1 (max = 16)\n"
	    "Extending the inode table     ");
	for (i = 0; i < 40; i++)
		prog_feed(p, "-");
	for (i = 0; i < 40; i++)
		prog_feed(p, "\b");
	for (i = 0; i < 18; i++)
		prog_feed(p, "X");
	dt_prog_text(p, 40, text, sizeof(text));
	CHECK(strcmp(text, "resize2fs /dev/vnd3a: pass 1, 45%, 40s") == 0);
	for (i = 0; i < 22; i++)
		prog_feed(p, "X");
	prog_feed(p, "\n");
	snprintf(want, sizeof(want), "%-30s", "Extending the inode table");
	for (i = 0; i < 40; i++)
		strlcat(want, "X", sizeof(want));
	CHECK(prog_n == 4 && strcmp(prog_out[3], want) == 0);
	prog_feed(p, "Begin pass 2 (max = 3)\n");
	dt_prog_text(p, 41, text, sizeof(text));
	CHECK(strcmp(text, "resize2fs /dev/vnd3a: pass 2, 0%, 41s") == 0);

	/* The time only, and a carriage return. */
	dt_prog_init(p, msdos);
	dt_prog_text(p, 80, text, sizeof(text));
	CHECK(strcmp(text, "newfs_msdos /dev/rsd4i: 1m 20s") == 0);
	dt_prog_text(p, 3700, text, sizeof(text));
	CHECK(strcmp(text, "newfs_msdos /dev/rsd4i: 1h 1m") == 0);
	dt_prog_init(p, none);
	prog_n = 0;
	prog_feed(p, "abc\rX\r\n");
	dt_prog_text(p, 2, text, sizeof(text));
	CHECK(prog_n == 1 && strcmp(prog_out[0], "Xbc") == 0 &&
	    strcmp(text, "slow: 2s") == 0);
	free(p);
}

/* Space under a c that holds a filesystem is not free (section 2). */
static void
test_free_under_c(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	char err[256];

	dt_disk_check(d);
	CHECK(d->nlfree == 1);
	d->part['c' - 'a'].fs.kind = DT_FS_FFS2;
	dt_disk_check(d);
	CHECK(d->nlfree == 0);
	CHECK(try_op(d, "create a size=1M", err, sizeof(err)) == -1 &&
	    strstr(err, "no free space") != NULL);
	free(d);
}

/* dt_disk_check can run again: the preview depends on it. */
static void
test_check_again(void)
{
	struct dt_disk *d = new_disk(100000, 0, 100000);
	int nfree, issues;

	add_part(d, 'a', 64, 1000, FS_BSDFFS);
	add_part(d, 'b', 500, 1000, FS_SWAP);
	dt_disk_check(d);
	nfree = d->nlfree;
	issues = d->part[0].issues;
	dt_disk_check(d);
	dt_disk_check(d);
	CHECK(d->nlfree == nfree && d->part[0].issues == issues);
	CHECK(strcmp(d->part[0].overlaps, "b") == 0);
	d->part[1].letter = 0;
	dt_disk_check(d);
	CHECK(d->part[0].issues == 0 && d->part[0].overlaps[0] == '\0');
	free(d);
}

/* resize of a letter: the rules of each filesystem, and the room. */
/* ffs_geometry P FRAGS: P holds an FFS2 of FRAGS fragments of 2K, with
 * cylinder groups of 1000 fragments that start their data at 50. */
static struct dt_part *
ffs_geometry(struct dt_part *p, uint64_t frags)
{
	p->fs.kind = DT_FS_FFS2;
	p->fs.ffs_frags = frags;
	p->fs.ffs_fsize = 2048;
	p->fs.ffs_fpg = 1000;
	p->fs.ffs_dblkno = 50;
	return p;
}

/* growfs reads the fstype in the label, and needs a filesystem that it
 * can see; one cylinder group not whole can grow by a fragment. */
static void
test_growfs(void)
{
	struct dt_disk *d = new_disk(100000, 64, 100000);
	char err[256];

	ffs_geometry(add_part(d, 'a', 64, 10000, FS_EXT2FS), 2500);
	ffs_geometry(add_part(d, 'e', 30000, 2000, FS_BSDFFS), 500);
	dt_disk_check(d);
	CHECK(try_op(d, "resize a size=rest", err, sizeof(err)) == -1 &&
	    strstr(err, "a has fstype ext2fs") != NULL &&
	    strstr(err, "\"type a fstype=4.2BSD\" first") != NULL);
	CHECK(try_op(d, "type a fstype=4.2BSD", err, sizeof(err)) == 0);
	CHECK(try_op(d, "resize a size=rest", err, sizeof(err)) == 0);
	CHECK(try_op(d, "resize e size=2004", err, sizeof(err)) == 0 &&
	    d->part['e' - 'a'].fs.ffs_frags == 501);
	CHECK(try_op(d, "create d size=8M fs=ffs2", err, sizeof(err)) == 0);
	CHECK(try_op(d, "resize d size=rest", err, sizeof(err)) == -1 &&
	    strstr(err, "new filesystem in this queue") != NULL);
	free(d);
}

static void
test_resize_part(void)
{
	struct dt_disk *d = new_disk(100000, 64, 100000);
	struct dt_part *p;
	char err[256];

	/* 2500 fragments of 2K: two whole cylinder groups and a half. */
	ffs_geometry(add_part(d, 'a', 64, 10000, FS_BSDFFS), 2500);
	add_part(d, 'b', 20000, 5000, FS_SWAP);
	p = add_part(d, 'd', 30000, 10000, FS_EXT2FS);
	p->fs.kind = DT_FS_EXT2;
	p->fs.have_space = 1;
	p->fs.size = 10000 * 512;
	p->fs.free = 2000 * 512;
	add_part(d, 'e', 50000, 10000, FS_MSDOS)->fs.kind = DT_FS_FAT32;
	add_part(d, 'f', 70000, 10000, FS_BSDFFS)->use = DT_USE_MOUNTED;
	add_part(d, 'g', 85000, 1000, FS_OTHER)->fs.kind = DT_FS_NTFS;
	add_part(d, 'h', 90000, 1000, FS_UNUSED);
	dt_disk_check(d);
	CHECK(dt_resize_room(d, 'a', 0) == 19936);
	CHECK(try_op(d, "resize a size=19937", err, sizeof(err)) == -1 &&
	    strstr(err, "19936 sectors) at most") != NULL);
	CHECK(try_op(d, "resize a size=5000", err, sizeof(err)) == -1 &&
	    strstr(err, "only larger") != NULL);
	CHECK(try_op(d, "resize a size=10000", err, sizeof(err)) == -1 &&
	    strstr(err, "already") != NULL);
	/* growfs adds whole cylinder groups only (spike R3): 3000
	 * fragments, 12000 sectors, at least. */
	CHECK(try_op(d, "resize a size=60%", err, sizeof(err)) == -1 &&
	    strstr(err, "a must be 5.9M (12000 sectors) at least") != NULL &&
	    strstr(err, "cylinder groups of 2.0M") != NULL);
	CHECK(try_op(d, "resize a size=11999", err, sizeof(err)) == -1);
	CHECK(try_op(d, "resize a size=12000", err, sizeof(err)) == 0 &&
	    d->part[0].size == 12000 && d->part[0].fs.ffs_frags == 3000);
	/* The next resize starts from the 3000 fragments of growfs. */
	CHECK(try_op(d, "resize a size=12500", err, sizeof(err)) == -1 &&
	    strstr(err, "(16000 sectors) at least") != NULL);
	CHECK(try_op(d, "resize a size=rest", err, sizeof(err)) == 0 &&
	    d->part[0].size == 19936 && (d->part[0].plan & DT_PLAN_RESIZE) &&
	    d->part[0].fs.ffs_frags == 4000);
	CHECK(try_op(d, "resize a size=rest", err, sizeof(err)) == -1 &&
	    strstr(err, "no free space right after a") != NULL);
	CHECK(try_op(d, "resize b size=1000", err, sizeof(err)) == 0 &&
	    d->part[1].size == 1000);
	CHECK(try_op(d, "resize b size=rest", err, sizeof(err)) == 0 &&
	    d->part[1].size == 10000);
	/* ext2 needs e2fsprogs (DISKTOOL_E2FSPROGS=none here), but not in
	 * an image: Apply writes only its tables. */
	CHECK(try_op(d, "resize d size=15000", err, sizeof(err)) == -1 &&
	    strstr(err, "e2fsprogs") != NULL);
	d->image = 1;
	CHECK(try_op(d, "resize d size=4000", err, sizeof(err)) == -1 &&
	    strstr(err, "of data") != NULL);
	CHECK(try_op(d, "resize d size=9000", err, sizeof(err)) == 0);
	CHECK(try_op(d, "resize d size=rest", err, sizeof(err)) == 0 &&
	    d->part[3].size == 20000);
	CHECK(try_op(d, "resize e size=12000", err, sizeof(err)) == -1 &&
	    strstr(err, "no tool resizes FAT") != NULL);
	CHECK(try_op(d, "resize f size=12000", err, sizeof(err)) == -1 &&
	    strstr(err, "mounted") != NULL);
	CHECK(try_op(d, "resize g size=2000", err, sizeof(err)) == -1 &&
	    strstr(err, "resizes FFS") != NULL);
	CHECK(try_op(d, "resize h size=500", err, sizeof(err)) == 0);
	CHECK(try_op(d, "resize h size=rest", err, sizeof(err)) == 0 &&
	    d->part[7].size == 10000);
	/* An ext2 that this queue resizes or makes has no figures of its
	 * data: it does not get smaller (a new 32M ext2 holds 1.0M). */
	CHECK(try_op(d, "resize d size=19000", err, sizeof(err)) == -1 &&
	    strstr(err, "make it smaller in a new queue") != NULL);
	CHECK(try_op(d, "format h fs=ext2", err, sizeof(err)) == 0);
	CHECK(try_op(d, "resize h size=2000", err, sizeof(err)) == -1 &&
	    strstr(err, "make it smaller in a new queue") != NULL);
	CHECK(try_op(d, "resize c size=1000", err, sizeof(err)) == -1);
	CHECK(try_op(d, "resize k size=1000", err, sizeof(err)) == -1 &&
	    strstr(err, "no partition k") != NULL);
	CHECK(try_op(d, "resize a", err, sizeof(err)) == -1 &&
	    strstr(err, "needs size=") != NULL);
	CHECK(try_op(d, "resize a size=0", err, sizeof(err)) == -1);
	free(d);
}

/* The figures of an ext2 of size sectors that holds 100 sectors of data,
 * as a new queue reads them from its superblock. */
static void
ext2_figures(struct dt_fs *fs, uint64_t size)
{
	fs->kind = DT_FS_EXT2;
	fs->have_space = 1;
	fs->size = size * 512;
	fs->free = (size - 100) * 512;
}

/* resize of entries: the OpenBSD area follows; letters follow entries. */
static void
test_resize_outer(void)
{
	struct dt_disk *d = new_disk(200000, 20000, 100000);
	char err[256];

	set_outer(d, 0, 0, 0x83, 2048, 10000);
	set_outer(d, 1, 3, 0xa6, 20000, 80000);
	d->outerfs[0].kind = DT_FS_EXT2;
	d->labelsect = 20001;
	add_part(d, 'a', 20064, 30000, FS_BSDFFS);
	add_part(d, 'i', 2048, 10000, FS_EXT2FS);
	d->part['c' - 'a'].size = 100000;	/* the old end */
	d->image = 1;
	dt_disk_check(d);
	CHECK(d->part['i' - 'a'].origin == DT_FROM_OUTER);
	CHECK(try_op(d, "resize mbr3 size=30000", err, sizeof(err)) == -1 &&
	    strstr(err, "a ends at sector 50063") != NULL);
	CHECK(try_op(d, "resize mbr3 size=rest", err, sizeof(err)) == 0);
	CHECK(d->outer[1].size == 180000 && d->bstart == 20000 &&
	    d->bend == 200000 && d->part['c' - 'a'].size == 200000);
	CHECK(try_op(d, "area end=max", err, sizeof(err)) == -1 &&
	    strstr(err, "already") != NULL);
	CHECK(try_op(d, "resize i size=12000", err, sizeof(err)) == -1 &&
	    strstr(err, "MBR 0") != NULL);
	CHECK(try_op(d, "resize mbr0 size=rest", err, sizeof(err)) == 0);
	CHECK(d->outer[0].size == 20000 - 2048 &&
	    d->part['i' - 'a'].size == 20000 - 2048 &&
	    d->part['i' - 'a'].origin == DT_FROM_OUTER);
	/* After a resize, the size of the data is not known until Apply:
	 * a shrink waits for a new queue, which reads the figures again. */
	CHECK(try_op(d, "resize mbr0 size=5000", err, sizeof(err)) == -1 &&
	    strstr(err, "make it smaller in a new queue") != NULL);
	ext2_figures(&d->outerfs[0], d->outer[0].size);
	CHECK(try_op(d, "resize mbr0 size=5000", err, sizeof(err)) == 0 &&
	    d->part['i' - 'a'].size == 5000);
	/* An entry with ext2 and no letter: a shrink needs one first. */
	d->part['i' - 'a'].letter = 0;
	dt_disk_check(d);
	ext2_figures(&d->outerfs[0], d->outer[0].size);
	CHECK(try_op(d, "resize mbr0 size=4000", err, sizeof(err)) == -1 &&
	    strstr(err, "check mbr0") != NULL);
	CHECK(try_op(d, "resize mbr0 size=6000", err, sizeof(err)) == 0 &&
	    d->part['i' - 'a'].letter == 'i' &&
	    d->part['i' - 'a'].size == 6000);
	d->outerfs[0].kind = DT_FS_FAT16;
	CHECK(try_op(d, "resize mbr0 size=7000", err, sizeof(err)) == -1 &&
	    strstr(err, "FAT") != NULL);
	free(d);
}

/* gpt-fix-end and area: a disk that has grown. */
static void
test_grown(void)
{
	struct dt_disk *d = new_disk(2000000, 64, 999967);
	char err[256];

	d->table = DT_TAB_GPT;
	d->gpt_first = 34;
	d->gpt_last = 999966;
	d->gpt_alt = 999999;
	d->gpt_nent = 128;
	d->gpt_entsize = 128;
	set_outer(d, 0, 0, 0, 64, 999903);
	d->outer[0].openbsd = 1;
	d->obsd = 0;
	d->labelsect = 65;
	add_part(d, 'a', 64, 100000, FS_BSDFFS);
	dt_warn(d, "the backup GPT header is at sector 999999, not at the "
	    "last sector 1999999: the disk may have grown");
	d->nwarn_read = d->nwarn;
	dt_disk_check(d);
	CHECK(try_op(d, "resize gpt0 size=rest", err, sizeof(err)) == -1 &&
	    strstr(err, "no free space") != NULL);
	CHECK(try_op(d, "gpt-fix-end", err, sizeof(err)) == 0);
	CHECK(d->gpt_alt == 1999999 && d->gpt_last == 1999966 &&
	    d->nwarn == 0);
	CHECK(try_op(d, "gpt-fix-end", err, sizeof(err)) == -1 &&
	    strstr(err, "already") != NULL);
	CHECK(try_op(d, "area end=1500000", err, sizeof(err)) == -1 &&
	    strstr(err, "inside the OpenBSD partition") != NULL);
	CHECK(try_op(d, "resize gpt0 size=rest", err, sizeof(err)) == 0 &&
	    d->outer[0].size == 1999903 && d->bend == 1999967);
	CHECK(try_op(d, "area start=100 end=50000", err, sizeof(err)) == -1 &&
	    strstr(err, "a (sectors 64 to 100063)") != NULL);
	CHECK(try_op(d, "area end=1500000", err, sizeof(err)) == 0 &&
	    d->bend == 1500000);
	CHECK(try_op(d, "area start=64", err, sizeof(err)) == -1 &&
	    strstr(err, "already") != NULL);
	CHECK(try_op(d, "area", err, sizeof(err)) == -1);
	CHECK(try_op(d, "area a end=max", err, sizeof(err)) == -1 &&
	    strstr(err, "whole disk") != NULL);
	CHECK(try_op(d, "resize a size=rest", err, sizeof(err)) == 0 &&
	    d->part[0].size == 1500000 - 64);
	d->table = DT_TAB_MBR;
	CHECK(try_op(d, "gpt-fix-end", err, sizeof(err)) == -1 &&
	    strstr(err, "no GPT") != NULL);
	free(d);
}

/* A stale c (the disk has grown) covers the whole disk again when an
 * operation changes the label (the kernel gives it that size), and not
 * when the label stays as it is. */
static void
test_stale_c(void)
{
	struct dt_disk *d = new_disk(2000000, 64, 999967);
	char err[256];

	d->part['c' - 'a'].size = 1000000;
	add_part(d, 'a', 64, 100000, FS_BSDFFS);
	dt_disk_check(d);
	CHECK(try_op(d, "mount a path=/home", err, sizeof(err)) == 0 &&
	    d->part['c' - 'a'].size == 1000000);
	CHECK(try_op(d, "type a fstype=ext2fs", err, sizeof(err)) == 0 &&
	    d->part['c' - 'a'].size == 2000000);
	/* newfs writes the label too. */
	d->part['c' - 'a'].size = 1000000;
	add_part(d, 'b', 200000, 100000, FS_BSDFFS);
	dt_disk_check(d);
	CHECK(try_op(d, "format b fs=ffs2", err, sizeof(err)) == 0 &&
	    d->part['c' - 'a'].size == 2000000);
	free(d);
}

/* Moves: the rules of a letter (plan, 5.3). */
static void
test_move_part(void)
{
	struct dt_disk *d = new_disk(100000, 64, 100000);
	struct dt_disk *before;
	static char steps[16][DT_INFOLEN];
	struct dt_op op;
	char err[256];
	int n, k, found;

	d->labelsect = 65;
	ffs_geometry(add_part(d, 'a', 64, 10000, FS_BSDFFS), 2500);
	add_part(d, 'b', 20000, 5000, FS_SWAP);
	add_part(d, 'd', 30000, 10000, FS_EXT2FS)->fs.kind = DT_FS_EXT2;
	add_part(d, 'e', 50000, 10000, FS_BSDFFS)->use = DT_USE_MOUNTED;
	dt_disk_check(d);
	CHECK(try_op(d, "move d", err, sizeof(err)) == -1 &&
	    strstr(err, "needs at=") != NULL);
	CHECK(try_op(d, "move e at=70000", err, sizeof(err)) == -1 &&
	    strstr(err, "is mounted") != NULL);
	CHECK(try_op(d, "move d at=22000", err, sizeof(err)) == -1 &&
	    strstr(err, "would lie on b") != NULL);
	CHECK(try_op(d, "move d at=95000", err, sizeof(err)) == -1 &&
	    strstr(err, "does not fit") != NULL);
	CHECK(try_op(d, "move d at=30000", err, sizeof(err)) == -1 &&
	    strstr(err, "already") != NULL);
	CHECK(try_op(d, "move c at=10", err, sizeof(err)) == -1 &&
	    strstr(err, "whole disk") != NULL);
	CHECK(try_op(d, "move d at=40000", err, sizeof(err)) == 0);
	CHECK(d->part['d' - 'a'].off == 40000 &&
	    (d->part['d' - 'a'].plan & DT_PLAN_MOVE));
	/* FFS leaves its first 8K, with the label sector, alone. */
	CHECK(try_op(d, "move a at=5000", err, sizeof(err)) == 0);
	CHECK(try_op(d, "move a at=64", err, sizeof(err)) == 0);
	/* Swap: the tables only; the steps say so. */
	if ((before = malloc(sizeof(*before))) == NULL)
		abort();
	*before = *d;
	CHECK(dt_op_parse("move b at=15000", &op, err, sizeof(err)) == 1 &&
	    dt_op_apply(d, &op, err, sizeof(err)) == 0);
	n = dt_op_steps(before, d, &op, steps, 16);
	CHECK(n == 1 && strstr(steps[0], "no data to move") != NULL);
	/* ext2: a check before, the journal, the label, a check after. */
	*before = *d;
	CHECK(dt_op_parse("move d at=39900", &op, err, sizeof(err)) == 1 &&
	    dt_op_apply(d, &op, err, sizeof(err)) == 0);
	n = dt_op_steps(before, d, &op, steps, 16);
	for (k = found = 0; k < n; k++)
		if (strstr(steps[k], "each piece goes in it first") != NULL)
			found++;
	CHECK(n == 6 && found == 1 && strstr(steps[0], "before the move") !=
	    NULL && strstr(steps[5], "after the move") != NULL);
	free(before);
	free(d);

	/* Data other than FFS on the label sector does not move. */
	d = new_disk(100000, 64, 100000);
	d->labelsect = 65;
	add_part(d, 'h', 64, 10000, FS_EXT2FS)->fs.kind = DT_FS_EXT2;
	dt_disk_check(d);
	CHECK(try_op(d, "move h at=20000", err, sizeof(err)) == -1 &&
	    strstr(err, "disklabel is in sector 65") != NULL);
	free(d);
}

/*
 * A move of the OpenBSD entry (Phase 14, D32): its disklabel and own
 * letters follow; c and the letters of other entries stay; nothing of the
 * disk in use.
 */
static struct dt_disk *
obsd_disk(void)
{
	struct dt_disk *d = new_disk(100000, 20000, 70000);

	set_outer(d, 0, 0, 0x0c, 2048, 10000);
	d->outerfs[0].kind = DT_FS_FAT32;
	set_outer(d, 1, 3, 0xa6, 20000, 50000);
	d->labelsect = 20001;
	add_part(d, 'a', 20064, 10000, FS_BSDFFS)->fs.kind = DT_FS_FFS2;
	add_part(d, 'd', 30064, 5000, FS_EXT2FS)->fs.kind = DT_FS_EXT2;
	add_part(d, 'i', 2048, 10000, FS_MSDOS)->fs.kind = DT_FS_FAT32;
	d->biosboot = 1;
	dt_disk_check(d);
	return d;
}

/*
 * The chain of logical entries (Phase 15): an MBR with no disklabel, an
 * extended entry at 200000 (600000 sectors), logical entry 4 with its EBR
 * at the start of the extended entry, and logical entry 5 with its EBR
 * 2048 sectors before it (as Linux tools make it).
 */
static struct dt_disk *
ext_disk(void)
{
	struct dt_disk *d = new_disk(1000000, 0, 0);

	d->haslabel = 0;
	memset(d->part, 0, sizeof(d->part));
	d->npart = 0;
	set_outer(d, 0, 0, 0x83, 2048, 100000);
	set_outer(d, 1, 1, 0x0f, 200000, 600000);
	d->outer[1].ebr = 200000;
	set_outer(d, 2, 4, 0x0c, 202048, 50000);
	d->outer[2].ebr = 200000;
	set_outer(d, 3, 5, 0x83, 300000, 50000);
	d->outer[3].ebr = 297952;
	dt_disk_check(d);
	return d;
}

static int
slot_at(const struct dt_disk *d, uint64_t start)
{
	int i;

	for (i = 0; i < d->nouter; i++)
		if (d->outer[i].start == start)
			return i;
	return -1;
}

static int
has_step(char (*steps)[DT_INFOLEN], int n, const char *s)
{
	int k;

	for (k = 0; k < n; k++)
		if (strstr(steps[k], s) != NULL)
			return 1;
	return 0;
}

static void
test_logical(void)
{
	struct dt_disk *d = ext_disk(), *before;
	struct dt_op op;
	uint8_t buf[512], old[512];
	uint64_t sect, lo, hi;
	char err[256], steps[20][DT_INFOLEN];
	int i, k, n;

	if ((before = malloc(sizeof(*before))) == NULL)
		abort();
	CHECK(dt_ext_slot(d) == 1 && dt_logical(d, 2) && !dt_logical(d, 1) &&
	    dt_logical_bad(d) == NULL);
	/* Free space in the extended entry: not the EBRs. */
	for (i = 0, k = 0; i < d->nofree; i++)
		if (d->ofree[i].logical && d->ofree[i].start == 252048 &&
		    d->ofree[i].size == 297952 - 252048)
			k++;
		else if (d->ofree[i].logical && d->ofree[i].start == 350000 &&
		    d->ofree[i].size == 450000)
			k++;
	CHECK(k == 2);
	dt_logical_room(d, 3, &lo, &hi);
	CHECK(lo == 252049 && hi == 800000);
	dt_logical_room(d, 2, &lo, &hi);
	CHECK(lo == 200001 && hi == 297952);

	/* EBR 0: its entry counts from itself, the link from the extended. */
	CHECK(dt_ebr_build(d, 0, NULL, NULL, buf, &sect) == 0 &&
	    sect == 200000);
	CHECK(buf[446 + 4] == 0x0c && dt_le32(buf + 446 + 8) == 2048 &&
	    dt_le32(buf + 446 + 12) == 50000);
	CHECK(buf[462 + 4] == 0x05 && dt_le32(buf + 462 + 8) == 97952 &&
	    dt_le32(buf + 462 + 12) == 350000 - 297952);
	CHECK(buf[478 + 4] == 0 && buf[510] == 0x55 && buf[511] == 0xaa);
	CHECK(dt_ebr_build(d, 1, NULL, NULL, buf, &sect) == 0 &&
	    sect == 297952 && dt_le32(buf + 446 + 8) == 2048 &&
	    buf[462 + 4] == 0);
	CHECK(dt_ebr_build(d, 2, NULL, NULL, buf, &sect) == -1);
	/* An EBR of the chain keeps its boot code and the CHS fields. */
	memcpy(old, buf, sizeof(old));
	memset(old, 0xcc, 446);
	old[446 + 1] = 0x12;
	CHECK(dt_ebr_build(d, 1, d, old, buf, &sect) == 0 && buf[0] == 0xcc &&
	    buf[446 + 1] == 0x12);
	CHECK(dt_ebr_build(d, 1, NULL, old, buf, &sect) == 0 && buf[0] == 0);

	/* A new logical entry at the end: mbr6, its EBR before it. */
	CHECK(try_op(d, "create mbr6 size=10M type=linux", err,
	    sizeof(err)) == 0);
	CHECK((i = slot_at(d, 350208)) != -1 && d->outer[i].index == 6 &&
	    d->outer[i].ebr == 350207 && d->outer[i].size == 20480);
	/* One in the gap: it becomes mbr5, and the others get higher numbers. */
	CHECK(try_op(d, "create mbr9 size=10M type=msdata", err,
	    sizeof(err)) == -1 && strstr(err, "the next one is mbr7") != NULL);
	CHECK(try_op(d, "create mbr4 at=260000 size=1M type=msdata", err,
	    sizeof(err)) == -1 && strstr(err, "is mbr5, not mbr4") != NULL);
	*before = *d;
	CHECK(dt_op_parse("create mbr5 size=10M type=msdata", &op, err,
	    sizeof(err)) == 1 && dt_op_apply(d, &op, err, sizeof(err)) == 0);
	CHECK((i = slot_at(d, 253952)) != -1 && d->outer[i].index == 5 &&
	    d->outer[i].ebr == 253951);
	CHECK(d->outer[slot_at(d, 300000)].index == 6 &&
	    d->outer[slot_at(d, 300000)].ebr == 297952 &&
	    d->outer[slot_at(d, 350208)].index == 7);
	n = dt_op_steps(before, d, &op, steps, 20);
	CHECK(has_step(steps, n, "extended boot record in sector 253951: "
	    "logical entry 5") && has_step(steps, n, "mbr5 is now mbr6, mbr6 "
	    "is now mbr7"));

	/* Refusals. */
	CHECK(try_op(d, "create mbr8 size=1M type=openbsd", err,
	    sizeof(err)) == -1 && strstr(err, "does not boot") != NULL);
	CHECK(try_op(d, "create mbr8 size=1M type=linux active=yes", err,
	    sizeof(err)) == -1 && strstr(err, "cannot be active") != NULL);
	CHECK(try_op(d, "create mbr8 size=1M type=extended", err,
	    sizeof(err)) == -1 && strstr(err, "cannot be an extended") != NULL);
	CHECK(try_op(d, "create mbr2 size=1M type=extended", err,
	    sizeof(err)) == -1 && strstr(err, "already") != NULL);
	CHECK(try_op(d, "delete mbr1", err, sizeof(err)) == -1 &&
	    strstr(err, "delete them first") != NULL);
	CHECK(try_op(d, "move mbr1 at=300000", err, sizeof(err)) == -1 &&
	    strstr(err, "extended entry") != NULL);
	CHECK(try_op(d, "resize mbr1 size=1G", err, sizeof(err)) == -1 &&
	    strstr(err, "extended entry") != NULL);
	CHECK(try_op(d, "type mbr5 type=extended", err, sizeof(err)) == -1);
	CHECK(try_op(d, "flags mbr5 active=yes", err, sizeof(err)) == -1 &&
	    strstr(err, "cannot be active") != NULL);
	CHECK(try_op(d, "recover mbr8 at=400000 size=1M found=ext2", err,
	    sizeof(err)) == -1 && strstr(err, "logical") != NULL);
	/* No disklabel: the kernel shows only the first one as a letter. */
	CHECK(try_op(d, "format mbr6 fs=ext2", err, sizeof(err)) == -1 &&
	    strstr(err, "shows no letter") != NULL);
	CHECK(try_op(d, "format mbr4 fs=fat16", err, sizeof(err)) == 0);
	/* A move stays between the entries next to it. */
	CHECK(try_op(d, "move mbr6 at=250000", err, sizeof(err)) == -1 &&
	    strstr(err, "stays between") != NULL);

	/* Down over its old EBR: the data for it waits in the journal. */
	*before = *d;
	CHECK(dt_op_parse("move mbr6 at=297952", &op, err, sizeof(err)) == 1 &&
	    dt_op_apply(d, &op, err, sizeof(err)) == 0);
	CHECK(op.keepebr == 297952 && d->outer[slot_at(d, 297952)].ebr ==
	    297951);
	n = dt_op_steps(before, d, &op, steps, 20);
	CHECK(has_step(steps, n, "the data for sector 297952 waits in the "
	    "journal") && has_step(steps, n, "sector 297952: its data, from "
	    "the journal"));
	/* Up: the EBR stays where it is. */
	CHECK(dt_op_parse("move mbr6 at=300000", &op, err, sizeof(err)) == 1 &&
	    dt_op_apply(d, &op, err, sizeof(err)) == 0 && op.keepebr == 0 &&
	    d->outer[slot_at(d, 300000)].ebr == 297951);
	CHECK(try_op(d, "resize mbr6 size=rest", err, sizeof(err)) == 0 &&
	    d->outer[slot_at(d, 300000)].size == 350207 - 300000);

	/* The first one goes: the next one gets the EBR at 200000. */
	CHECK(try_op(d, "delete mbr4", err, sizeof(err)) == 0);
	CHECK(d->outer[slot_at(d, 253952)].index == 4 &&
	    d->outer[slot_at(d, 253952)].ebr == 200000 &&
	    d->outer[slot_at(d, 300000)].index == 5 &&
	    d->outer[slot_at(d, 350208)].index == 6);
	/* The rest go, then the extended entry, whose EBR is then empty. */
	CHECK(try_op(d, "delete mbr6", err, sizeof(err)) == 0 &&
	    try_op(d, "delete mbr5", err, sizeof(err)) == 0 &&
	    try_op(d, "delete mbr4", err, sizeof(err)) == 0);
	CHECK(dt_ebr_build(d, 0, NULL, NULL, buf, &sect) == 0 &&
	    sect == 200000 && buf[446 + 4] == 0 && buf[462 + 4] == 0 &&
	    buf[510] == 0x55);
	CHECK(try_op(d, "delete mbr1", err, sizeof(err)) == 0 &&
	    dt_ext_slot(d) == -1);
	/* A new one: its EBR is empty. */
	*before = *d;
	CHECK(dt_op_parse("create mbr2 size=100M type=extended", &op, err,
	    sizeof(err)) == 1 && dt_op_apply(d, &op, err, sizeof(err)) == 0);
	CHECK((i = dt_ext_slot(d)) != -1 && d->outer[i].mbrtype == 0x0f &&
	    d->outer[i].ebr == d->outer[i].start);
	n = dt_op_steps(before, d, &op, steps, 20);
	CHECK(has_step(steps, n, "an empty extended boot record"));
	free(d);

	/* A chain that disktool does not change: the entries out of order. */
	d = ext_disk();
	d->outer[2].index = 5;
	d->outer[3].index = 4;
	CHECK(dt_logical_bad(d) != NULL);
	CHECK(try_op(d, "delete mbr5", err, sizeof(err)) == -1 &&
	    strstr(err, "does not change this chain") != NULL);
	free(d);
	d = ext_disk();
	d->outer[3].ebr = 100;
	CHECK(dt_logical_bad(d) != NULL);
	free(d);
	free(before);
}

static void
test_move_openbsd(void)
{
	struct dt_disk *d = obsd_disk(), *before;
	struct dt_op op;
	char err[256], steps[20][DT_INFOLEN];
	int k, n, found;

	if ((before = malloc(sizeof(*before))) == NULL)
		abort();
	*before = *d;
	CHECK(d->part['i' - 'a'].origin == DT_FROM_OUTER &&
	    d->part['a' - 'a'].origin == DT_OWN);
	CHECK(dt_op_parse("move mbr3 at=40000", &op, err, sizeof(err)) == 1 &&
	    dt_op_apply(d, &op, err, sizeof(err)) == 0);
	CHECK(op.area == 1 && op.bootagain == 1 && op.was_off == 20000 &&
	    op.off == 40000 && op.len == 35064 - 20000);
	CHECK(d->outer[1].start == 40000 && d->outer[1].size == 50000 &&
	    d->bstart == 40000 && d->bend == 90000 && d->labelsect == 40001);
	CHECK(d->part['a' - 'a'].off == 40064 && d->part['d' - 'a'].off ==
	    50064 && d->part['i' - 'a'].off == 2048 &&
	    d->part['c' - 'a'].off == 0 && d->part['c' - 'a'].size == 100000);
	CHECK((d->part['a' - 'a'].plan & DT_PLAN_MOVE) &&
	    !(d->part['i' - 'a'].plan & DT_PLAN_MOVE));
	dt_disk_check(d);
	CHECK(d->part['a' - 'a'].origin == DT_OWN && d->part['a' - 'a'].issues ==
	    0 && d->part['i' - 'a'].origin == DT_FROM_OUTER);
	n = dt_op_steps(before, d, &op, steps, 20);
	for (k = found = 0; k < n; k++) {
		if (strstr(steps[k], "before the move") != NULL ||
		    strstr(steps[k], "after the move") != NULL)
			found++;
		if (strstr(steps[k], "waits in the journal") != NULL)
			found += 10;
	}
	CHECK(found == 4);
	CHECK(n > 4 && strstr(steps[2], "OpenBSD partition (its disklabel and "
	    "a and d, 7.4M): sectors 20000 to 35063 to sectors 40000 to "
	    "55063") != NULL);
	CHECK(strstr(steps[n - 4], "installboot -v -r FOLDER") != NULL &&
	    strstr(steps[n - 3], "journal: removed") != NULL);

	/* Back down: the data for the old label sector waits. */
	*before = *d;
	CHECK(dt_op_parse("move mbr3 at=30000", &op, err, sizeof(err)) == 1 &&
	    dt_op_apply(d, &op, err, sizeof(err)) == 0);
	CHECK(d->labelsect == 30001 && d->part['a' - 'a'].off == 30064);
	n = dt_op_steps(before, d, &op, steps, 20);
	for (k = found = 0; k < n; k++)
		if (strstr(steps[k], "the data for sector 40001 waits") != NULL ||
		    strstr(steps[k], "sector 40001: its data") != NULL)
			found++;
	CHECK(found == 2);
	free(d);

	/* No biosboot: no installboot, and it says so. */
	d = obsd_disk();
	d->biosboot = 0;
	*before = *d;
	CHECK(dt_op_parse("move mbr3 at=40000", &op, err, sizeof(err)) == 1 &&
	    dt_op_apply(d, &op, err, sizeof(err)) == 0 && !op.bootagain);
	n = dt_op_steps(before, d, &op, steps, 20);
	CHECK(strstr(steps[n - 4], "holds no biosboot") != NULL);
	free(d);

	/* Refusals. */
	d = obsd_disk();
	d->part['i' - 'a'].use = DT_USE_MOUNTED;
	CHECK(try_op(d, "move mbr3 at=40000", err, sizeof(err)) == -1 &&
	    strstr(err, "i is mounted: nothing of the disk") != NULL);
	d->part['i' - 'a'].use = 0;
	d->part['c' - 'a'].fs.kind = DT_FS_FFS2;
	CHECK(try_op(d, "move mbr3 at=40000", err, sizeof(err)) == -1 &&
	    strstr(err, "c holds a ffs2 filesystem") != NULL);
	d->part['c' - 'a'].fs.kind = DT_FS_NONE;
	add_part(d, 'e', 80000, 1000, FS_BSDFFS);
	dt_disk_check(d);
	CHECK(try_op(d, "move mbr3 at=40000", err, sizeof(err)) == -1 &&
	    strstr(err, "e is stale") != NULL);
	d->part['e' - 'a'].letter = 0;
	dt_disk_check(d);
	CHECK(try_op(d, "move mbr3 at=10000", err, sizeof(err)) == -1 &&
	    strstr(err, "would lie on MBR entry 0") != NULL);
	d->newlabel = 1;
	CHECK(try_op(d, "move mbr3 at=40000", err, sizeof(err)) == -1 &&
	    strstr(err, "new in this queue") != NULL);
	d->newlabel = 0;
	d->labelsect = 1;
	CHECK(try_op(d, "move mbr3 at=40000", err, sizeof(err)) == -1 &&
	    strstr(err, "holds no disklabel") != NULL);
	free(d);
	free(before);
}

/* Moves of entries: a letter follows. */
static void
test_move_outer(void)
{
	struct dt_disk *d = new_disk(100000, 20000, 100000);
	char err[256];

	d->table = DT_TAB_GPT;
	d->gpt_first = 34;
	d->gpt_last = 99966;
	set_outer(d, 0, 0, 0, 2048, 10000);
	dt_strlcpy(d->outer[0].type, "C12A7328-F81F-11D2-BA4B-00A0C93EC93B",
	    sizeof(d->outer[0].type));
	d->outerfs[0].kind = DT_FS_FAT16;
	set_outer(d, 1, 1, 0, 20000, 79966);
	d->outer[1].openbsd = 1;
	d->obsd = 1;
	set_outer(d, 2, 2, 0, 13000, 5000);
	d->outerfs[2].kind = DT_FS_FAT32;
	d->labelsect = 20001;
	add_part(d, 'i', 2048, 10000, FS_MSDOS);
	dt_disk_check(d);
	CHECK(try_op(d, "move i at=1000", err, sizeof(err)) == -1 &&
	    strstr(err, "move that entry") != NULL);
	CHECK(try_op(d, "move gpt1 at=30000", err, sizeof(err)) == -1 &&
	    strstr(err, "does not fit at sector 30000") != NULL);
	CHECK(try_op(d, "move gpt0 at=4000", err, sizeof(err)) == -1 &&
	    strstr(err, "would lie on GPT entry 2") != NULL);
	CHECK(try_op(d, "move gpt0 at=10", err, sizeof(err)) == -1 &&
	    strstr(err, "sectors 34 to 99966") != NULL);
	CHECK(try_op(d, "move gpt2 at=12500", err, sizeof(err)) == -1 &&
	    strstr(err, "queue \"check gpt2\" first") != NULL);
	CHECK(try_op(d, "move gpt0 at=1000", err, sizeof(err)) == 0);
	CHECK(d->outer[0].start == 1000 && d->part['i' - 'a'].off == 1000 &&
	    d->part['i' - 'a'].origin == DT_FROM_OUTER);
	d->outerfs[0].problem[0] = 'x';
	CHECK(try_op(d, "move gpt0 at=2000", err, sizeof(err)) == -1 &&
	    strstr(err, "does not move it") != NULL);
	free(d);
}

static int
other_disk(void *arg, const char *name, const struct dt_disk **out,
    char *err, size_t esize)
{
	if (strcmp(name, "sd9") != 0) {
		snprintf(err, esize, "%s", "not here");
		return -1;
	}
	*out = arg;
	return 0;
}

/* A chunk with the metadata of chunk id of a volume of n chunks. */
static void
sr_meta(struct dt_part *p, uint32_t level, uint32_t id, uint32_t n,
    const char *uuid)
{
	p->sr.valid = 1;
	p->sr.version = 6;
	p->sr.level = level;
	p->sr.chunkid = id;
	p->sr.nchunk = n;
	dt_strlcpy(p->sr.uuid, uuid, sizeof(p->sr.uuid));
}

/* softraid, attach and detach, as the queue checks them (Phase 8). */
static void
test_softraid_ops(void)
{
	struct dt_disk *d = new_disk(400000, 64, 400000), *d0, *o, *pv;
	struct dt_queue *q;
	struct dt_part *f;
	struct dt_op op;
	char err[256];

	dt_strlcpy(d->name, "sd8", sizeof(d->name));
	add_part(d, 'a', 64, 100000, FS_RAID);		/* no metadata */
	add_part(d, 'b', 100064, 2000, FS_RAID);	/* too small */
	add_part(d, 'e', 110000, 50000, FS_BSDFFS);
	sr_meta(add_part(d, 'f', 200000, 100000, FS_RAID), 1, 0, 2, "u1");
	dt_disk_check(d);
	if ((d0 = malloc(sizeof(*d0))) == NULL)
		abort();
	*d0 = *d;

	CHECK(dt_op_parse("softraid a", &op, err, sizeof(err)) == -1 &&
	    strstr(err, "needs level=raid1 or level=crypto") != NULL);
	CHECK(dt_op_parse("softraid a level=raid5", &op, err,
	    sizeof(err)) == -1 && strstr(err, "give raid1 or crypto") != NULL);
	CHECK(dt_op_parse("softraid gpt1 level=crypto", &op, err,
	    sizeof(err)) == -1 && strstr(err, "disklabel letter") != NULL);
	CHECK(dt_op_parse("softraid a level=raid1 with=sd2:mbr0", &op, err,
	    sizeof(err)) == -1 && strstr(err, "fstype RAID") != NULL);
	CHECK(dt_op_parse("softraid a level=crypto passfile=pf", &op, err,
	    sizeof(err)) == -1 && strstr(err, "full path") != NULL);
	CHECK(dt_op_parse("softraid a level=raid1 with=sd2:a,b,sd3:d", &op,
	    err, sizeof(err)) == 1 && op.nchunk == 4 &&
	    strcmp(op.chunk[1].disk, "sd2") == 0 && op.chunk[2].disk[0] ==
	    '\0' && op.chunk[2].letter == 'b' && op.chunk[3].letter == 'd');
	CHECK(dt_op_parse("softraid a level=raid1 with=b,d,e,f", &op, err,
	    sizeof(err)) == -1 && strstr(err, "3 chunks at most") != NULL);

	CHECK(try_op(d, "softraid a level=raid1", err, sizeof(err)) == -1 &&
	    strstr(err, "two chunks or more") != NULL);
	CHECK(try_op(d, "softraid a level=crypto with=f", err,
	    sizeof(err)) == -1 && strstr(err, "one chunk") != NULL);
	CHECK(try_op(d, "softraid e level=crypto", err, sizeof(err)) == -1 &&
	    strstr(err, "sd8e has fstype 4.2BSD") != NULL);
	CHECK(try_op(d, "softraid b level=crypto", err, sizeof(err)) == -1 &&
	    strstr(err, "2576 sectors") != NULL);
	CHECK(try_op(d, "softraid a level=raid1 with=a", err, sizeof(err)) ==
	    -1 && strstr(err, "named twice") != NULL);
	CHECK(try_op(d, "softraid a level=raid1 with=f passfile=/etc/pf", err,
	    sizeof(err)) == -1 && strstr(err, "passfile= is for") != NULL);
	CHECK(try_op(d, "softraid a level=raid1 with=f", err, sizeof(err)) ==
	    0 && (d->part[0].plan & DT_PLAN_SOFTRAID) &&
	    (d->part['f' - 'a'].plan & DT_PLAN_SOFTRAID));
	CHECK(try_op(d, "delete a", err, sizeof(err)) == -1 &&
	    strstr(err, "new softraid volume in this queue") != NULL);
	CHECK(try_op(d, "softraid f level=crypto", err, sizeof(err)) == -1 &&
	    strstr(err, "new softraid volume in this queue") != NULL);
	CHECK(try_op(d, "detach f", err, sizeof(err)) == -1 &&
	    strstr(err, "new queue") != NULL);

	/* attach: all the chunks of one volume. */
	*d = *d0;
	CHECK(try_op(d, "attach a", err, sizeof(err)) == -1 &&
	    strstr(err, "no softraid metadata") != NULL);
	CHECK(try_op(d, "attach f", err, sizeof(err)) == -1 &&
	    strstr(err, "has 2 chunks: give them all") != NULL);
	CHECK(try_op(d, "attach f with=a", err, sizeof(err)) == -1 &&
	    strstr(err, "sd8a has no softraid metadata") != NULL);
	if ((o = malloc(sizeof(*o))) == NULL || (pv = malloc(sizeof(*pv))) ==
	    NULL || (q = malloc(sizeof(*q))) == NULL)
		abort();
	*o = *d0;
	dt_strlcpy(o->name, "sd9", sizeof(o->name));
	sr_meta(&o->part['a' - 'a'], 1, 1, 2, "u1");
	sr_meta(&o->part['b' - 'a'], 1, 0, 2, "u1");
	sr_meta(&o->part['f' - 'a'], 1, 1, 2, "u2");
	*pv = *d;
	dt_queue_init(q, d);
	q->find = other_disk;
	q->find_arg = o;
	CHECK(dt_queue_add(q, "attach f with=sd9:b", pv, err, sizeof(err)) ==
	    -1 && strstr(err, "both chunk 1") != NULL);
	CHECK(dt_queue_add(q, "attach f with=sd9:f", pv, err, sizeof(err)) ==
	    -1 && strstr(err, "another volume") != NULL);
	CHECK(dt_queue_add(q, "attach f with=sd9:a passfile=/etc/pf", pv, err,
	    sizeof(err)) == -1 && strstr(err, "passfile= is for") != NULL);
	CHECK(dt_queue_add(q, "attach f with=sd9:a", pv, err, sizeof(err)) ==
	    1 && q->op[0].level == 1 && q->op[0].nchunk == 2 &&
	    strcmp(q->op[0].chunk[1].disk, "sd9") == 0 &&
	    q->op[0].chunk[1].off == 64 &&
	    (pv->part['f' - 'a'].plan & DT_PLAN_ATTACH));
	/* A chunk on the other disk that is in use. */
	o->part['a' - 'a'].use = DT_USE_RAID;
	CHECK(dt_queue_add(q, "softraid a level=raid1 with=sd9:a", pv, err,
	    sizeof(err)) == -1 && strstr(err, "it is a softraid chunk") !=
	    NULL);

	/* detach: not while the volume is in use (S8c). */
	*d = *d0;
	CHECK(try_op(d, "detach a", err, sizeof(err)) == -1 &&
	    strstr(err, "not an attached softraid chunk") != NULL);
	f = &d->part['f' - 'a'];
	f->use = DT_USE_RAID;
	dt_strlcpy(f->srdev, "sd3", sizeof(f->srdev));
	dt_strlcpy(f->srbusy, "sd3a is mounted on /mnt", sizeof(f->srbusy));
	CHECK(try_op(d, "delete f", err, sizeof(err)) == -1 &&
	    strstr(err, "is a softraid chunk") != NULL);
	CHECK(try_op(d, "detach f", err, sizeof(err)) == -1 &&
	    strstr(err, "sd3, the volume of f, is in use (sd3a is mounted on "
	    "/mnt)") != NULL);
	f->srbusy[0] = '\0';
	CHECK(try_op(d, "detach f", err, sizeof(err)) == 0 &&
	    d->part['f' - 'a'].use == 0 &&
	    (d->part['f' - 'a'].plan & DT_PLAN_DETACH));
	/* A chunk that is not attached holds data, as a filesystem does. */
	CHECK(try_op(d, "delete f", err, sizeof(err)) == 0);
	free(q);
	free(pv);
	free(o);
	free(d0);
	free(d);
}

/* Copies: a new partition of the same size, with the data. */
static void
test_copy(void)
{
	struct dt_disk *d = new_disk(100000, 64, 100000), *o, *pv;
	struct dt_queue *q;
	struct dt_part *p;
	char err[256];

	d->labelsect = 65;
	add_part(d, 'b', 20000, 5000, FS_SWAP);
	add_part(d, 'd', 30000, 10000, FS_EXT2FS)->fs.kind = DT_FS_EXT2;
	add_part(d, 'e', 50000, 10000, FS_BSDFFS)->use = DT_USE_MOUNTED;
	dt_disk_check(d);
	CHECK(try_op(d, "copy d", err, sizeof(err)) == -1 &&
	    strstr(err, "needs to=") != NULL);
	CHECK(try_op(d, "copy d to=e", err, sizeof(err)) == -1 &&
	    strstr(err, "exists") != NULL);
	CHECK(try_op(d, "copy b to=g", err, sizeof(err)) == -1 &&
	    strstr(err, "is swap") != NULL);
	CHECK(try_op(d, "copy e to=g", err, sizeof(err)) == -1 &&
	    strstr(err, "is mounted") != NULL);
	CHECK(try_op(d, "copy c to=g", err, sizeof(err)) == -1 &&
	    strstr(err, "whole disk") != NULL);
	CHECK(try_op(d, "copy d to=g at=31000", err, sizeof(err)) == -1 &&
	    strstr(err, "not in free space") != NULL);
	CHECK(try_op(d, "copy d to=g type=linux", err, sizeof(err)) == -1 &&
	    strstr(err, "type= is for") != NULL);
	CHECK(try_op(d, "copy d to=g", err, sizeof(err)) == 0);
	p = &d->part['g' - 'a'];
	CHECK(p->off == 2048 && p->size == 10000 && p->fstype == FS_EXT2FS &&
	    p->fs.kind == DT_FS_EXT2 && (p->plan & DT_PLAN_COPY));
	CHECK(try_op(d, "copy g to=h at=60000", err, sizeof(err)) == 0);
	CHECK(d->part['h' - 'a'].off == 60000);

	/* From another disk: found by the queue, once. */
	if ((o = malloc(sizeof(*o))) == NULL || (pv = malloc(sizeof(*pv))) ==
	    NULL || (q = malloc(sizeof(*q))) == NULL)
		abort();
	*o = *d;
	dt_strlcpy(o->name, "sd9", sizeof(o->name));
	o->labelsect = 1;
	*pv = *d;
	dt_queue_init(q, d);
	CHECK(dt_queue_add(q, "copy sd9:d to=k", pv, err, sizeof(err)) == -1 &&
	    strstr(err, "needs that disk open") != NULL);
	q->find = other_disk;
	q->find_arg = o;
	CHECK(dt_queue_add(q, "copy sd8:d to=k", pv, err, sizeof(err)) == -1 &&
	    strstr(err, "not here") != NULL);
	CHECK(dt_queue_add(q, "copy sd9:e to=k", pv, err, sizeof(err)) == -1 &&
	    strstr(err, "is mounted") != NULL);
	CHECK(dt_queue_add(q, "copy sd9:d to=k", pv, err, sizeof(err)) == 1);
	CHECK(strcmp(q->op[0].src.disk, "sd9") == 0 && q->op[0].src.label == 1 &&
	    strcmp(q->op[0].text, "copy sd9:d to=k") == 0 &&
	    pv->part['k' - 'a'].size == 10000);
	o->secsize = 4096;
	CHECK(dt_queue_add(q, "copy sd9:d to=l", pv, err, sizeof(err)) == -1 &&
	    strstr(err, "same sector size") != NULL);
	free(q);
	free(pv);
	free(o);
	free(d);

	/* Entries: the type follows; a letter to an entry needs type=. */
	d = new_disk(100000, 20000, 100000);
	d->table = DT_TAB_GPT;
	d->gpt_first = 34;
	d->gpt_last = 99966;
	set_outer(d, 0, 0, 0, 2048, 5000);
	dt_strlcpy(d->outer[0].type, "C12A7328-F81F-11D2-BA4B-00A0C93EC93B",
	    sizeof(d->outer[0].type));
	d->outerfs[0].kind = DT_FS_FAT16;
	set_outer(d, 1, 1, 0, 20000, 79966);
	d->outer[1].openbsd = 1;
	d->obsd = 1;
	d->labelsect = 20001;
	add_part(d, 'i', 2048, 5000, FS_MSDOS);
	ffs_geometry(add_part(d, 'a', 20064, 9000, FS_BSDFFS), 2000);
	dt_disk_check(d);
	CHECK(try_op(d, "copy gpt1 to=gpt3", err, sizeof(err)) == -1 &&
	    strstr(err, "OpenBSD partition") != NULL);
	CHECK(try_op(d, "copy a to=gpt3 type=linux", err, sizeof(err)) == -1 &&
	    strstr(err, "FFS goes in the disklabel") != NULL);
	CHECK(try_op(d, "copy i to=gpt3", err, sizeof(err)) == -1 &&
	    strstr(err, "needs type=") != NULL);
	CHECK(try_op(d, "copy gpt0 to=gpt3 at=12048", err, sizeof(err)) == 0);
	CHECK(d->nouter == 3 && d->outer[2].start == 12048 &&
	    strcmp(d->outer[2].type, d->outer[0].type) == 0 &&
	    d->outerfs[2].kind == DT_FS_FAT16);
	/* The check of the copy needs a letter: the queue adds one. */
	CHECK(d->part['j' - 'a'].letter == 'j' &&
	    d->part['j' - 'a'].off == 12048);
	CHECK(try_op(d, "copy gpt0 to=d", err, sizeof(err)) == 0);
	CHECK(d->part['d' - 'a'].fstype == FS_MSDOS &&
	    d->part['d' - 'a'].off >= 30000);
	free(d);
}

/* The journal: its head, the two slots, a torn slot, a damaged head. */
static void
test_journal(void)
{
	struct dt_journal j, r;
	char dir[] = "/tmp/disktool-unit.XXXXXXXXXX", err[256], c;
	int fd;

	if (mkdtemp(dir) == NULL)
		abort();
	memset(&j, 0, sizeof(j));
	j.fd = -1;
	snprintf(j.path, sizeof(j.path), "%s/move.journal", dir);
	dt_strlcpy(j.disk, "sd1", sizeof(j.disk));
	dt_strlcpy(j.duid, "0123456789abcdef", sizeof(j.duid));
	dt_strlcpy(j.op, "move d at=4000", sizeof(j.op));
	j.secsize = 512;
	j.nsect = 100000;
	j.letter = 'd';
	j.entry = -1;
	j.fs = DT_FS_EXT2;
	j.src = 2048;
	j.dst = 4000;
	j.len = 10000;
	j.chunk = 2048;
	j.buffered = 1;
	j.keep = UINT64_MAX;
	j.area = UINT64_MAX;
	CHECK(dt_journal_read(j.path, &r, 0, err, sizeof(err)) == 0);
	CHECK(dt_journal_start(&j, err, sizeof(err)) == 0);
	r = j;
	CHECK(dt_journal_start(&r, err, sizeof(err)) == -1 &&
	    strstr(err, "a move was stopped") != NULL);
	CHECK(dt_journal_read(j.path, &r, 0, err, sizeof(err)) == 1);
	CHECK(r.letter == 'd' && r.src == 2048 && r.dst == 4000 &&
	    r.len == 10000 && r.chunk == 2048 && r.buffered == 1 &&
	    r.keep == UINT64_MAX && r.state == DT_J_COPY && r.done == 0 &&
	    strcmp(r.op, "move d at=4000") == 0 &&
	    strcmp(r.duid, "0123456789abcdef") == 0 &&
	    dt_journal_chunks(&r) == 5);
	CHECK(dt_journal_state(&j, DT_J_COPY, 1, 0, err, sizeof(err)) == 0);
	CHECK(dt_journal_state(&j, DT_J_COPY, 2, 0, err, sizeof(err)) == 0);
	CHECK(dt_journal_state(&j, DT_J_BACK, 1, 2, err, sizeof(err)) == 0);
	CHECK(dt_journal_read(j.path, &r, 0, err, sizeof(err)) == 1 &&
	    r.state == DT_J_BACK && r.done == 1 && r.total == 2);
	/* A torn write of the last slot: the state before it. */
	if ((fd = open(j.path, O_RDWR)) == -1)
		abort();
	c = 'X';
	CHECK(pwrite(fd, &c, 1, 4096 + 512 * (off_t)(j.seq & 1) + 4) == 1);
	CHECK(dt_journal_read(j.path, &r, 0, err, sizeof(err)) == 1 &&
	    r.state == DT_J_COPY && r.done == 2);
	CHECK(pwrite(fd, &c, 1, 4096 + 512 * (off_t)((j.seq + 1) & 1) + 4) ==
	    1);
	CHECK(dt_journal_read(j.path, &r, 0, err, sizeof(err)) == -1 &&
	    strstr(err, "damaged") != NULL);
	CHECK(dt_journal_state(&j, DT_J_TABLES, 5, 0, err, sizeof(err)) == 0);
	CHECK(dt_journal_read(j.path, &r, 0, err, sizeof(err)) == 1 &&
	    r.state == DT_J_TABLES);
	CHECK(pwrite(fd, &c, 1, 40) == 1);
	CHECK(dt_journal_read(j.path, &r, 0, err, sizeof(err)) == -1);
	close(fd);
	CHECK(dt_journal_remove(&j, err, sizeof(err)) == 0);
	CHECK(dt_journal_read(j.path, &r, 0, err, sizeof(err)) == 0);
	rmdir(dir);
}

/*
 * The crash tests of a move, in a file of NSECT sectors: every stop point
 * of every chunk, then finish or back, for moves up and down, longer and
 * shorter than a chunk. Sector KEEP is a label: never written.
 */
#define NSECT	400
#define LEN	50
#define CHUNK	8
#define SRC	100
#define KEEP	101
#define KEEP3	99	/* keep 3: the EBR of a logical entry, before it */
#define KEPT(k)	((k) == 3 ? KEEP3 : KEEP)

struct crash {
	char		 dir[64];
	char		 img[96];
	uint8_t		 want[NSECT * 512];	/* the file before */
	uint8_t		 got[NSECT * 512];
};

static void
crash_image(struct crash *c, int keep)
{
	uint32_t x = 12345;
	int fd, i;

	memset(c->want, 0, sizeof(c->want));
	for (i = SRC * 512; i < (SRC + LEN) * 512; i++) {
		x = x * 1103515245 + 12345;
		c->want[i] = (uint8_t)(x >> 16);
	}
	if (keep)
		memset(c->want + KEPT(keep) * 512, keep == 3 ? 'E' : 'L', 512);
	if ((fd = open(c->img, O_RDWR | O_CREAT | O_TRUNC, 0600)) == -1 ||
	    write(fd, c->want, sizeof(c->want)) != (ssize_t)sizeof(c->want))
		abort();
	close(fd);
}

static int
crash_src(struct crash *c, struct dt_src *s)
{
	char err[256];

	return dt_open_image(c->img, 512, s, err, sizeof(err)) == 0 &&
	    (close(s->fd), (s->fd = open(c->img, O_RDWR)) != -1) ? 0 : -1;
}

static void
crash_journal(struct crash *c, struct dt_journal *j, uint64_t dst,
    int keep)
{
	uint64_t shift = dst > SRC ? dst - SRC : SRC - dst;

	memset(j, 0, sizeof(*j));
	j->fd = -1;
	snprintf(j->path, sizeof(j->path), "%s/move.journal", c->dir);
	dt_strlcpy(j->disk, c->img, sizeof(j->disk));
	dt_strlcpy(j->op, "move d", sizeof(j->op));
	j->image = 1;
	j->secsize = 512;
	j->nsect = NSECT;
	j->letter = 'd';
	j->entry = -1;
	j->src = SRC;
	j->dst = dst;
	j->len = LEN;
	j->chunk = CHUNK;
	j->buffered = shift < CHUNK && shift < LEN;
	j->keep = keep ? KEPT(keep) : UINT64_MAX;
	/* keep 2: a move of the OpenBSD partition, its label in KEEP. */
	j->area = keep == 2 ? SRC : UINT64_MAX;
	/* keep 3: a logical entry, its old EBR in KEEP3 (Phase 15). */
	j->ebr = keep == 3;
}

/* Runs the move (back 0) or the put-back (back 1) in a child, stopped. */
static void
crash_child(struct crash *c, uint64_t dst, int keep, int start, int back,
    const char *stop)
{
	struct dt_journal j;
	struct dt_src s;
	char err[256];
	pid_t pid;
	int st, rc = 0;

	fflush(stdout);
	fflush(stderr);
	if ((pid = fork()) == -1)
		abort();
	if (pid == 0) {
		if (freopen("/dev/null", "w", stdout) == NULL)
			_exit(3);
		setenv("DISKTOOL_STOP", stop, 1);
		dt_stop_reset();
		if (crash_src(c, &s) == -1)
			_exit(3);
		if (start) {
			crash_journal(c, &j, dst, keep);
			if (dt_journal_start(&j, err, sizeof(err)) == -1)
				_exit(4);
		} else {
			snprintf(j.path, sizeof(j.path), "%s/move.journal",
			    c->dir);
			if (dt_journal_read(j.path, &j, 1, err,
			    sizeof(err)) != 1)
				_exit(5);
		}
		rc = back ? dt_move_back(&s, &j, err, sizeof(err)) :
		    dt_move_copy(&s, &j, err, sizeof(err));
		_exit(rc == 0 ? 0 : 6);
	}
	while (waitpid(pid, &st, 0) == -1)
		;
	(void)rc;
}

/* Finish or back after the stops; then the file must be as it should. */
static int
crash_end(struct crash *c, uint64_t dst, int keep, int back)
{
	struct dt_journal j;
	struct dt_src s;
	char err[256], path[128];
	uint64_t a, b;
	int fd, rc, i;

	snprintf(path, sizeof(path), "%s/move.journal", c->dir);
	if (crash_src(c, &s) == -1)
		return -1;
	rc = dt_journal_read(path, &j, 1, err, sizeof(err));
	if (rc == 1 && ((keep == 2) != (j.area == SRC) ||
	    (keep == 3) != j.ebr))
		rc = -1;
	if (rc == 1)
		rc = back ? dt_move_back(&s, &j, err, sizeof(err)) :
		    dt_move_copy(&s, &j, err, sizeof(err));
	else
		rc = -1;
	/* The tables would be written here; then the kept sector. */
	if (rc == 0 && !back)
		rc = dt_move_saved(&s, &j, err, sizeof(err));
	if (rc == 0)
		rc = dt_journal_remove(&j, err, sizeof(err));
	else if (j.fd != -1)
		close(j.fd);
	dt_close(&s);
	if (rc == -1)
		return -1;
	if ((fd = open(c->img, O_RDONLY)) == -1 ||
	    read(fd, c->got, sizeof(c->got)) != (ssize_t)sizeof(c->got))
		abort();
	close(fd);
	/*
	 * The label sector never changes; that of keep 2 only by back. The
	 * old EBR of keep 3 gets data only by finish, when it is in the new
	 * place.
	 */
	if ((keep == 1 || (keep >= 2 && back) || (keep == 3 &&
	    (KEEP3 < dst || KEEP3 >= dst + LEN))) &&
	    memcmp(c->got + KEPT(keep) * 512, c->want + KEPT(keep) * 512,
	    512) != 0)
		return -2;
	/* keep 2: all of it moves, the label too, and KEEP gets its data. */
	if (keep >= 2 && back) {
		for (i = 0; i < LEN; i++)
			if (memcmp(c->got + (SRC + i) * 512, c->want +
			    (SRC + i) * 512, 512) != 0)
				return -7;
	} else if (keep >= 2) {
		for (i = 0; i < LEN; i++)
			if (memcmp(c->got + (dst + i) * 512, c->want +
			    (SRC + i) * 512, 512) != 0)
				return -8;
	}
	if (keep >= 2) {
		a = SRC < dst ? SRC : dst;
		b = (SRC > dst ? SRC : dst) + LEN;
		return memcmp(c->got, c->want, a * 512) == 0 &&
		    memcmp(c->got + b * 512, c->want + b * 512, (NSECT - b) *
		    512) == 0 ? 0 : -6;
	}
	/*
	 * Back: the data at src. The sector whose new place is the label
	 * sector was not copied (the first 8K of an FFS): it can differ.
	 */
	if (back) {
		for (i = 0; i < LEN; i++)
			if (!(keep && dst + (uint64_t)i == KEEP) &&
			    memcmp(c->got + (SRC + i) * 512, c->want +
			    (SRC + i) * 512, 512) != 0)
				return -3;
		return 0;
	}
	/* Finish: the data at dst, with zeros for the copy of the label. */
	for (i = 0; i < LEN; i++) {
		if (dst + (uint64_t)i == KEEP && keep)
			continue;
		if (keep && SRC + i == KEEP) {
			for (a = 0; a < 512; a++)
				if (c->got[(dst + i) * 512 + a] != 0)
					return -4;
			continue;
		}
		if (memcmp(c->got + (dst + i) * 512, c->want + (SRC + i) * 512,
		    512) != 0)
			return -5;
	}
	/* Outside the old and the new place: nothing changed. */
	a = SRC < dst ? SRC : dst;
	b = (SRC > dst ? SRC : dst) + LEN;
	return memcmp(c->got, c->want, a * 512) == 0 &&
	    memcmp(c->got + b * 512, c->want + b * 512, (NSECT - b) * 512) ==
	    0 ? 0 : -6;
}

/*
 * DISKTOOL_CRASH=all: each stopped move is stopped once more, in the
 * put-back or the copy after it, before the last finish or back.
 */
static void
test_crash(void)
{
	static const int shifts[] = { 1, 5, 7, 8, 9, 30, 60, -1, -5, -8, -9,
	    -30, -60 };
	static const char points[] = "dbhwsj";
	const char *all = getenv("DISKTOOL_CRASH");
	struct crash *c;
	char stop[32];
	uint64_t dst, n = (LEN + CHUNK - 1) / CHUNK;
	int si, pi, k, back, keep, rc, runs = 0, bad = 0, nested, out;
	int nnest = all != NULL && strcmp(all, "all") == 0 ? 2 : 1;

	/* The finish and back print what they do: not here. */
	fflush(stdout);
	if ((out = dup(STDOUT_FILENO)) == -1 ||
	    freopen("/dev/null", "w", stdout) == NULL)
		abort();
	if ((c = calloc(1, sizeof(*c))) == NULL)
		abort();
	snprintf(c->dir, sizeof(c->dir), "%s", "/tmp/disktool-crash.XXXXXXXX");
	if (mkdtemp(c->dir) == NULL)
		abort();
	snprintf(c->img, sizeof(c->img), "%s/a.img", c->dir);
	for (si = 0; si < (int)(sizeof(shifts) / sizeof(shifts[0])); si++)
	for (keep = 0; keep < 4; keep++)
	for (pi = 0; points[pi] != '\0'; pi++)
	for (k = 0; k < (int)n; k++)
	for (back = 0; back < 2; back++)
	for (nested = 0; nested < nnest; nested++) {
		dst = (uint64_t)((int)SRC + shifts[si]);
		/* The journal holds no chunk when the move is a chunk or more. */
		if ((points[pi] == 'd' || points[pi] == 'b') &&
		    (shifts[si] >= CHUNK || shifts[si] <= -CHUNK))
			continue;
		crash_image(c, keep);
		snprintf(stop, sizeof(stop), "%d:%c", k, points[pi]);
		crash_child(c, dst, keep, 1, 0, stop);
		/* A second stop: in the put-back (or the copy) after it. */
		if (nested) {
			snprintf(stop, sizeof(stop), "%d:%c", k / 2,
			    points[(pi + 2) % 6]);
			crash_child(c, dst, keep, 0, !back, stop);
		}
		runs++;
		if ((rc = crash_end(c, dst, keep, back)) != 0) {
			if (bad++ < 10)
				fprintf(stderr, "crash: shift %d keep %d stop "
				    "%d:%c%s %s: %d\n", shifts[si], keep, k,
				    points[pi], nested ? " and again" : "",
				    back ? "back" : "finish", rc);
		}
	}
	fflush(stdout);
	if (dup2(out, STDOUT_FILENO) == -1)
		abort();
	close(out);
	CHECK(bad == 0);
	CHECK(runs > 1000);
	printf("test_unit: %d stopped moves%s, each finished or put back\n",
	    runs, nnest == 2 ? " (half of them stopped twice)" : "");
	unlink(c->img);
	rmdir(c->dir);
	free(c);
}

/* The automatic layout (auto.c) and the auto operation. */
static void
test_auto(void)
{
	static const char *const mbr[] = { "init mbr",
	    "create mbr3 size=rest type=openbsd active=yes", NULL };
	static const char *const gpt[] = { "init gpt",
	    "create gpt0 size=260M type=efi fs=fat32",
	    "create gpt1 size=rest type=openbsd", NULL };
	struct dt_disk *d;
	struct dt_op op;
	struct dt_part *p;
	char err[256], text[2048];
	int k;

	/* 8G, 1G of RAM: the medium layout; the fstab as the installer's. */
	d = build(16777216, mbr);
	CHECK(dt_op_parse("auto ram=1G", &op, err, sizeof(err)) == 1);
	CHECK(op.ram == 1073741824ULL);
	CHECK(dt_op_apply(d, &op, err, sizeof(err)) == 0);
	CHECK(strcmp(op.autoletters, "abde") == 0 && op.layout == 1);
	CHECK(d->part[0].off == 2048 && d->part[0].size == 2227680 &&
	    strcmp(d->part[0].mount, "/") == 0 &&
	    d->part[0].planfs == DT_FS_FFS2);
	CHECK(d->part[1].fstype == FS_SWAP && d->part[1].size == 524288 &&
	    !(d->part[1].plan & DT_PLAN_FORMAT));
	CHECK(dt_auto_fstab(d, &op, "0123456789abcdef", text,
	    sizeof(text)) == 0);
	CHECK(strcmp(text, "0123456789abcdef.b none swap sw\n"
	    "0123456789abcdef.a / ffs rw 1 1\n"
	    "0123456789abcdef.e /home ffs rw,nodev,nosuid 1 2\n"
	    "0123456789abcdef.d /usr ffs rw,wxallowed,nodev 1 2\n") == 0);
	/* Again on the same area: its letters are its own now. */
	CHECK(try_op(d, "auto", err, sizeof(err)) == -1 &&
	    strstr(err, "delete abde first") != NULL);
	free(d);

	/* 20G GPT with EFI: the large layout skips i, the EFI letter. */
	d = build(41943040, gpt);
	CHECK(dt_op_parse("auto ram=4G", &op, err, sizeof(err)) == 1);
	CHECK(dt_op_apply(d, &op, err, sizeof(err)) == 0);
	CHECK(strcmp(op.autoletters, "abdefghjkl") == 0 && op.layout == 0);
	CHECK(d->part['i' - 'a'].origin == DT_FROM_OUTER);
	CHECK(dt_auto_fstab(d, &op, "x", text, sizeof(text)) == 0 &&
	    strstr(text, "x.h /usr/local ffs rw,wxallowed,nodev 1 2\n") !=
	    NULL && strstr(text, "x.j /usr/src ffs rw,nodev,nosuid 1 2\n") !=
	    NULL && strstr(text, "x.g /usr/X11R6 ffs rw,nodev 1 2\n") != NULL);
	/* "/usr!" sorts before "/usr/": /usr comes before /usr/X11R6. */
	CHECK(strstr(text, " /usr ffs") < strstr(text, " /usr/X11R6 ffs"));
	free(d);

	/* Little RAM: swap is twice the RAM, and /var gets twice more. */
	d = build(41943040, mbr);
	CHECK(try_op(d, "auto ram=128M", err, sizeof(err)) == 0);
	CHECK(d->part[1].fstype == FS_SWAP && d->part[1].size == 524288);
	free(d);

	/* No ram=: the RAM of this machine; none known: no growth. */
	dt_set_physmem(2147483648ULL);
	d = build(16777216, mbr);
	CHECK(dt_op_parse("auto", &op, err, sizeof(err)) == 1 &&
	    dt_op_apply(d, &op, err, sizeof(err)) == 0 &&
	    op.ramused == 2147483648ULL);
	free(d);
	dt_set_physmem(0);

	/* 4096-byte sectors: fsize is the sector size, FFS stays aligned. */
	d = new_disk(5242880, 0, 5242880);	/* 20G */
	d->secsize = 4096;
	d->table = DT_TAB_NONE;
	d->haslabel = 0;
	d->npart = 0;
	memset(d->part, 0, sizeof(d->part));
	dt_disk_check(d);
	CHECK(dt_op_parse("auto ram=4G", &op, err, sizeof(err)) == 1 &&
	    dt_op_apply(d, &op, err, sizeof(err)) == 0 && op.layout == 0);
	for (k = 0; op.autoletters[k] != '\0'; k++) {
		p = &d->part[op.autoletters[k] - 'a'];
		if (p->fstype != FS_BSDFFS)
			continue;
		CHECK(DISKLABELV1_FFS_FSIZE(p->fragblock) == 4096);
		CHECK(p->size % 8 == 0 && (p->off == 0 || p->off % 8 == 0));
	}
	free(d);

	/* Refused: no OpenBSD partition; too small; keys. */
	d = ops_disk();
	CHECK(try_op(d, "delete mbr3", err, sizeof(err)) == 0);
	CHECK(try_op(d, "create mbr0 size=rest type=linux", err,
	    sizeof(err)) == 0);
	CHECK(try_op(d, "auto", err, sizeof(err)) == -1 &&
	    strstr(err, "no OpenBSD partition") != NULL);
	free(d);
	d = new_disk(1000, 0, 1000);
	d->table = DT_TAB_NONE;
	d->haslabel = 0;
	d->npart = 0;
	memset(d->part, 0, sizeof(d->part));
	dt_disk_check(d);
	CHECK(try_op(d, "auto", err, sizeof(err)) == -1 &&
	    strstr(err, "too small for the automatic layout") != NULL);
	free(d);
	CHECK(dt_op_parse("auto ram=4", &op, err, sizeof(err)) == -1 &&
	    strstr(err, "unit") != NULL);
	CHECK(dt_op_parse("auto ram=4g", &op, err, sizeof(err)) == -1);
	CHECK(dt_op_parse("auto fstab=new.fstab", &op, err, sizeof(err)) ==
	    -1 && strstr(err, "full path") != NULL);
	CHECK(dt_op_parse("auto fstab=/etc/fstab", &op, err, sizeof(err)) ==
	    -1);
	CHECK(dt_op_parse("auto a", &op, err, sizeof(err)) == -1 &&
	    strstr(err, "takes no partition") != NULL);
	CHECK(dt_op_parse("installboot root=/mnt", &op, err, sizeof(err)) ==
	    -1);
}

/* installboot: what it needs on GPT, MBR and a disk with no table. */
static void
test_installboot(void)
{
	static const char *const gpt[] = { "init gpt",
	    "create gpt0 size=260M type=efi",
	    "create gpt1 size=rest type=openbsd", "auto ram=1G", NULL };
	static const char *const mbr[] = { "init mbr",
	    "create mbr3 size=rest type=openbsd", NULL };
	struct dt_disk *d;
	char err[256];

	d = build(16777216, gpt);
	CHECK(try_op(d, "installboot", err, sizeof(err)) == -1 &&
	    strstr(err, "no FAT filesystem: format gpt0 fs=fat32") != NULL);
	CHECK(try_op(d, "format gpt0 fs=fat32", err, sizeof(err)) == 0);
	CHECK(try_op(d, "installboot", err, sizeof(err)) == 0 && d->planboot);
	CHECK(dt_boot_entry(d) == 0);
	free(d);

	d = build(16777216, mbr);
	CHECK(try_op(d, "installboot", err, sizeof(err)) == -1 &&
	    strstr(err, "needs a disklabel") != NULL);
	CHECK(try_op(d, "create a size=1G fs=none", err, sizeof(err)) == 0);
	CHECK(try_op(d, "installboot", err, sizeof(err)) == -1 &&
	    strstr(err, "not active") != NULL);
	CHECK(try_op(d, "flags mbr3 active=yes", err, sizeof(err)) == 0);
	CHECK(try_op(d, "installboot", err, sizeof(err)) == -1 &&
	    strstr(err, "needs a with FFS") != NULL);
	CHECK(try_op(d, "format a fs=ffs2", err, sizeof(err)) == 0);
	d->part[0].use = DT_USE_MOUNTED;
	CHECK(try_op(d, "installboot", err, sizeof(err)) == -1 &&
	    strstr(err, "a is in use") != NULL);
	d->part[0].use = 0;
	CHECK(try_op(d, "installboot", err, sizeof(err)) == 0);
	free(d);

	/* A GPT with no EFI system partition. */
	d = build(16777216, (const char *const[]){ "init gpt",
	    "create gpt0 size=rest type=openbsd", "auto ram=1G", NULL });
	CHECK(try_op(d, "installboot", err, sizeof(err)) == -1 &&
	    strstr(err, "needs an EFI system partition") != NULL);
	free(d);

	/*
	 * No table: biosboot would go in sector 0, and be read as an MBR
	 * (found by test_newdisk.sh).
	 */
	d = build(16777216, (const char *const[]){ "auto ram=1G", NULL });
	CHECK(try_op(d, "installboot", err, sizeof(err)) == -1 &&
	    strstr(err, "needs an MBR or a GPT") != NULL && !d->planboot);
	free(d);
}

/* init on a used disk whose entries are deleted: an empty table. */
static void
test_init_empty(void)
{
	static const char *const q[] = { "init mbr",
	    "create mbr0 size=10M type=msdata", NULL };
	struct dt_disk *d;
	char err[256];

	d = build(1048576, q);
	CHECK(try_op(d, "init gpt", err, sizeof(err)) == -1 &&
	    strstr(err, "delete the entries first") != NULL);
	CHECK(try_op(d, "delete mbr0", err, sizeof(err)) == 0);
	CHECK(try_op(d, "init gpt", err, sizeof(err)) == 0 &&
	    d->table == DT_TAB_GPT && d->newtable);
	CHECK(try_op(d, "init mbr", err, sizeof(err)) == 0 &&
	    d->table == DT_TAB_MBR);
	free(d);
}

int
main(int argc, char *argv[])
{
	char err[256];

	/* tests/test_progress.sh: run a tool as Apply runs it. */
	if (argc > 2 && strcmp(argv[1], "run") == 0) {
		if (dt_test_run(argv + 2, err, sizeof(err)) == -1) {
			printf("%s\n", err);
			return 1;
		}
		return 0;
	}
	/* Rules that depend on e2fsprogs give the same answer everywhere. */
	setenv("DISKTOOL_E2FSPROGS", "none", 1);
	test_bytes();
	test_human();
	test_guid();
	test_devname();
	test_overlap();
	test_c_in_use();
	test_fs_on_c();
	test_raid();
	test_softraid_ops();
	test_origins();
	test_outside_pastend();
	test_free();
	test_outer_warnings();
	test_protective();
	test_hybrid_overlap();
	test_rows();
	test_rows_label_only();
	test_bar();
	test_bar_free_under();
	test_bar_hybrid();
	test_bar_marked();
	test_info();
	test_flags();
	test_op_parse();
	test_op_create();
	test_op_rules();
	test_op_outer();
	test_fat_spc();
	test_msdata_type();
	test_label_inside();
	test_check_toobig();
	test_write_gpt();
	test_write_mbr();
	test_entry_letter();
	test_queue();
	test_queue_replay();
	test_progress();
	test_relabel();
	test_uuid();
	test_recover();
	test_find();
	test_duid();
	test_now();
	test_watch();
	test_check_again();
	test_free_under_c();
	test_resize_part();
	test_growfs();
	test_stale_c();
	test_resize_outer();
	test_grown();
	test_move_part();
	test_move_outer();
	test_move_openbsd();
	test_logical();
	test_copy();
	test_journal();
	test_crash();
	test_auto();
	test_installboot();
	test_init_empty();
	if (fails != 0) {
		fprintf(stderr, "test_unit: %d of %d checks failed\n", fails,
		    checks);
		return 1;
	}
	printf("test_unit: %d checks passed\n", checks);
	return 0;
}
