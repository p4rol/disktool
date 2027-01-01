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
 * find.c: lost partitions (Phase 13). The quick search reads a few sectors
 * at places where a partition can start: each 1 MiB boundary, and 63 and
 * 64 sectors after it; the start of each free space, and its 8K to 64K
 * boundaries (a partition deleted from the table started there). It keeps
 * a filesystem, a disklabel or a GPT only when the other fields of what it
 * read agree. Reads only.
 */
#include <sys/param.h>
#include <sys/disklabel.h>
#include <ufs/ffs/fs.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disktool.h"

#define STEP_BYTES	(1024 * 1024)
/* The bytes after a place that the probes read: to the FFS2 superblock. */
#define PLACE_BYTES	(SBLOCK_UFS2 + SBLOCKSIZE)
#define MAXREG		(2 * DT_MAXFREE + 1)
#define OPENBSD_GUID	"824CC7A0-36A8-11E3-890A-952519AD3F61"

struct region {
	uint64_t	 start;
	uint64_t	 end;
};

struct search {
	const struct dt_src	*src;
	const struct dt_disk	*d;
	struct dt_finds		*out;
	uint8_t			*buf;
	size_t			 bufsize;
};

static int	held(const struct dt_disk *, uint64_t, int);

/* Does an entry or a letter of d hold find f now (a queue brought it back)? */
int
dt_found_held(const struct dt_disk *d, const struct dt_found *f)
{
	/* A GPT is a find only on a disk with none. */
	if (f->kind == DT_FOUND_GPT)
		return d->table == DT_TAB_GPT;
	return held(d, f->start, f->kind);
}

const char *
dt_found_name(const struct dt_found *f)
{
	if (f->kind == DT_FOUND_LABEL)
		return "disklabel";
	if (f->kind == DT_FOUND_GPT)
		return "GPT";
	if (f->fs == DT_FS_SWAP_LINUX)
		return "linux swap";
	return dt_fs_name(f->fs);
}

static void
text_field(char *dst, size_t dlen, const uint8_t *src, size_t slen)
{
	size_t n = 0, i;

	for (i = 0; i < slen && src[i] != '\0' && n + 1 < dlen; i++)
		dst[n++] = src[i] >= 0x20 && src[i] < 0x7f ? (char)src[i] : '?';
	while (n > 0 && dst[n - 1] == ' ')
		n--;
	dst[n] = '\0';
}

/* What entry or letter of the disk the sectors start to start + size
 * overlap: "gpt1", "a"; "" for none. */
static void
overlaps(const struct dt_disk *d, uint64_t start, uint64_t size, char *buf,
    size_t bsize)
{
	const struct dt_outer *o;
	const struct dt_part *p;
	int i;

	buf[0] = '\0';
	for (i = 0; i < d->nouter; i++) {
		o = &d->outer[i];
		if (o->openbsd || o->extended || o->mbrtype == 0xee)
			continue;
		if (start < o->start + o->size && o->start < start + size) {
			snprintf(buf, bsize, "%s%d", d->table == DT_TAB_GPT ?
			    "gpt" : "mbr", o->index);
			return;
		}
	}
	if (!d->haslabel)
		return;
	for (i = 0; i < d->npart; i++) {
		p = &d->part[i];
		if (p->letter == 0 || p->letter == 'c' || p->size == 0 ||
		    p->origin == DT_FROM_OUTER)
			continue;
		if (start < p->off + p->size && p->off < start + size) {
			snprintf(buf, bsize, "%c", p->letter);
			return;
		}
	}
}

/* Is there an entry or a letter that starts there? Then it is not lost. */
static int
held(const struct dt_disk *d, uint64_t start, int kind)
{
	const struct dt_outer *o;
	const struct dt_part *p;
	int i;

	for (i = 0; i < d->nouter; i++) {
		o = &d->outer[i];
		if (o->start == start && !o->extended &&
		    (kind == DT_FOUND_LABEL) == (o->openbsd != 0))
			return 1;
	}
	if (kind == DT_FOUND_LABEL || !d->haslabel)
		return 0;
	for (i = 0; i < d->npart; i++) {
		p = &d->part[i];
		if (p->letter != 0 && p->letter != 'c' && p->size != 0 &&
		    p->off == start)
			return 1;
	}
	return 0;
}

static void
add(struct search *s, int kind, int fs, uint64_t start, uint64_t size,
    const char *label, const char *text, const char *why)
{
	struct dt_finds *out = s->out;
	struct dt_found *f;
	char what[16];
	int i;

	if (size == 0 || start >= s->d->nsect || size > s->d->nsect - start)
		return;
	for (i = 0; i < out->n; i++)
		if (out->f[i].kind == kind && out->f[i].fs == fs &&
		    out->f[i].start == start)
			return;
	if (kind != DT_FOUND_GPT && held(s->d, start, kind))
		return;
	if (out->n == DT_MAXFOUND) {
		out->more++;
		return;
	}
	f = &out->f[out->n++];
	memset(f, 0, sizeof(*f));
	f->kind = kind;
	f->fs = fs;
	f->start = start;
	f->size = size;
	dt_strlcpy(f->label, label, sizeof(f->label));
	dt_strlcpy(f->text, text, sizeof(f->text));
	dt_strlcpy(f->why, why, sizeof(f->why));
	if (f->why[0] == '\0' && kind != DT_FOUND_GPT) {
		overlaps(s->d, start, size, what, sizeof(what));
		if (what[0] != '\0')
			snprintf(f->why, sizeof(f->why), "it overlaps %s", what);
	}
}

/* The probe of fsinfo.c, over the rest of the disk from sector c. */
static void
probe_rest(struct search *s, uint64_t c, struct dt_fs *fs)
{
	dt_fs_probe(s->src, c, s->d->nsect - c, fs);
}

static void
find_ffs(struct search *s, uint64_t c, const uint8_t *sbp)
{
	struct fs sb;
	struct cg cg;
	struct dt_fs fs;
	uint8_t *cgbuf;
	uint64_t off;
	char text[160] = "";
	int ok;

	memcpy(&sb, sbp, sizeof(sb) < SBLOCKSIZE ? sizeof(sb) : SBLOCKSIZE);
	if (sb.fs_ncg <= 0 || sb.fs_cblkno <= 0 || sb.fs_fpg <= 0 ||
	    sb.fs_fsize < 512)
		return;
	probe_rest(s, c, &fs);
	if ((fs.kind != DT_FS_FFS1 && fs.kind != DT_FS_FFS2) ||
	    fs.ffs_frags == 0 || strcmp(fs.problem, DT_FS_TOOBIG) == 0)
		return;
	/*
	 * Each cylinder group holds a copy of the superblock. Only the first
	 * copy has the header of group 0 where fs_cblkno says.
	 */
	off = c * s->src->secsize + (uint64_t)sb.fs_cblkno * sb.fs_fsize;
	if ((cgbuf = malloc(s->src->secsize > sizeof(cg) ? s->src->secsize :
	    sizeof(cg) + s->src->secsize)) == NULL)
		return;
	ok = dt_read_bytes(s->src, off, sizeof(cg), cgbuf) == 0;
	if (ok) {
		memcpy(&cg, cgbuf, sizeof(cg));
		ok = cg.cg_magic == CG_MAGIC && cg.cg_cgx == 0;
	}
	free(cgbuf);
	if (!ok)
		return;
	if (sb.fs_fsmnt[0] != '\0') {
		snprintf(text, sizeof(text), "last mounted on ");
		text_field(text + strlen(text), sizeof(text) - strlen(text),
		    (const uint8_t *)sb.fs_fsmnt, sizeof(sb.fs_fsmnt));
	}
	add(s, DT_FOUND_FS, fs.kind, c, fs.ffs_frags * fs.ffs_fsize /
	    s->src->secsize, fs.label, text, "");
}

static void
find_ext2(struct search *s, uint64_t c, const uint8_t *p)
{
	const uint8_t *sb = p + 1024;
	struct dt_fs fs;
	uint32_t log, bpg;
	char text[160] = "", mnt[65];
	int i;

	log = dt_le32(sb + 24);
	if (log > 6)
		return;
	/* A copy in another block group says its group here. */
	if (dt_le16(sb + 90) != 0)
		return;
	if (dt_le32(sb + 20) != (log == 0 ? 1U : 0U) || dt_le32(sb) == 0)
		return;
	bpg = dt_le32(sb + 32);
	if (bpg == 0 || bpg > 8U << (10 + log))
		return;
	probe_rest(s, c, &fs);
	if ((fs.kind != DT_FS_EXT2 && fs.kind != DT_FS_EXT3 &&
	    fs.kind != DT_FS_EXT4) || !fs.have_space ||
	    strcmp(fs.problem, DT_FS_TOOBIG) == 0)
		return;
	/* A copy of one found before, at the start of a group of it. */
	for (i = 0; i < s->out->n; i++)
		if (s->out->f[i].fs == fs.kind && s->out->f[i].start < c &&
		    c < s->out->f[i].start + s->out->f[i].size &&
		    strstr(s->out->f[i].text, fs.uuid) != NULL)
			return;
	text_field(mnt, sizeof(mnt), sb + 136, 64);
	if (mnt[0] != '\0')
		snprintf(text, sizeof(text), "UUID %s, last mounted on %s",
		    fs.uuid, mnt);
	else
		snprintf(text, sizeof(text), "UUID %s", fs.uuid);
	add(s, DT_FOUND_FS, fs.kind, c, fs.size / s->src->secsize, fs.label,
	    text, fs.kind == DT_FS_EXT2 ? "" : "OpenBSD does not support it, "
	    "but recover brings back its entry");
}

static void
find_fat(struct search *s, uint64_t c, const uint8_t *p)
{
	struct dt_fs fs;
	uint8_t *fat;
	uint32_t bps, res;
	uint64_t tot;
	char text[160] = "";
	int ok;

	if (!((p[0] == 0xeb && p[2] == 0x90) || p[0] == 0xe9))
		return;
	if (p[21] != 0xf0 && p[21] < 0xf8)
		return;
	probe_rest(s, c, &fs);
	if ((fs.kind != DT_FS_FAT12 && fs.kind != DT_FS_FAT16 &&
	    fs.kind != DT_FS_FAT32) || fs.problem[0] != '\0')
		return;
	bps = dt_le16(p + 11);
	res = dt_le16(p + 14);
	tot = dt_le16(p + 19) ? dt_le16(p + 19) : dt_le32(p + 32);
	/* The FAT starts with the media byte, then 0xff. */
	if ((fat = malloc(bps)) == NULL)
		return;
	ok = dt_read_bytes(s->src, c * s->src->secsize + (uint64_t)res * bps,
	    bps, fat) == 0 && fat[0] == p[21] && fat[1] == 0xff;
	free(fat);
	if (!ok)
		return;
	if (fs.uuid[0] != '\0')
		snprintf(text, sizeof(text), "volume ID %s", fs.uuid);
	add(s, DT_FOUND_FS, fs.kind, c, (tot * bps + s->src->secsize - 1) /
	    s->src->secsize, fs.label, text, "");
}

static void
find_ntfs(struct search *s, uint64_t c, const uint8_t *p)
{
	uint32_t bps = dt_le16(p + 11);
	uint64_t total = dt_le64(p + 40);

	if (bps < 512 || bps > 4096 || (bps & (bps - 1)) != 0 || total == 0 ||
	    total > UINT64_MAX / bps - 1)
		return;
	/* The copy of the boot sector is in the sector after the volume. */
	add(s, DT_FOUND_FS, DT_FS_NTFS, c, ((total + 1) * bps +
	    s->src->secsize - 1) / s->src->secsize, "", "",
	    "disktool does not recover NTFS");
}

static void
find_swap(struct search *s, uint64_t c, const uint8_t *p)
{
	uint32_t last;
	char label[17], text[64];

	if (dt_le32(p + 1024) != 1 || (last = dt_le32(p + 1028)) == 0)
		return;
	text_field(label, sizeof(label), p + 1024 + 28, 16);
	snprintf(text, sizeof(text), "%u pages of 4K", last + 1);
	add(s, DT_FOUND_FS, DT_FS_SWAP_LINUX, c, ((uint64_t)last + 1) * 4096 /
	    s->src->secsize, label, text, "disktool does not recover Linux "
	    "swap");
}

static void
find_label(struct search *s, uint64_t c, const uint8_t *sect)
{
	const struct dt_disk *d = s->d;
	struct disklabel l, sum;
	uint64_t bstart, bend;
	char text[160];
	int k, n = 0;

	if (dt_label_parse(sect, s->src->secsize, &l) == -1)
		return;
	sum = l;
	dt_label_checksum(&sum);
	if (sum.d_checksum != l.d_checksum)
		return;
	if (d->haslabel && c + 1 == d->labelsect)
		return;
	bstart = DL_GETBSTART(&l);
	bend = DL_GETBEND(&l);
	if (bstart < c || bend <= bstart || bend > d->nsect)
		return;
	for (k = 0; k < l.d_npartitions && k < MAXPARTITIONS; k++)
		if (k != 2 && DL_GETPSIZE(&l.d_partitions[k]) != 0 &&
		    l.d_partitions[k].p_fstype != FS_UNUSED)
			n++;
	snprintf(text, sizeof(text), "%d letter%s, DUID "
	    "%02x%02x%02x%02x%02x%02x%02x%02x", n, n == 1 ? "" : "s",
	    l.d_uid[0], l.d_uid[1], l.d_uid[2], l.d_uid[3], l.d_uid[4],
	    l.d_uid[5], l.d_uid[6], l.d_uid[7]);
	add(s, DT_FOUND_LABEL, DT_FS_NONE, c, bend - c, "", text,
	    d->table == DT_TAB_NONE ? "a disk with no MBR or GPT reads the "
	    "disklabel in sector 1 only" : "");
}

/* What the place at sector c holds; p has avail bytes from c. */
static void
probe_place(struct search *s, uint64_t c, const uint8_t *p, size_t avail)
{
	uint32_t ss = s->src->secsize;
	struct fs sb;

	if (avail >= 512 && p[510] == 0x55 && p[511] == 0xaa) {
		if (memcmp(p + 3, "NTFS    ", 8) == 0)
			find_ntfs(s, c, p);
		else
			find_fat(s, c, p);
	}
	if (avail >= 2 * (size_t)ss)
		find_label(s, c, p + ss);
	if (avail >= 2048 && dt_le16(p + 1024 + 56) == 0xef53)
		find_ext2(s, c, p);
	if (avail >= 4096 && memcmp(p + 4086, "SWAPSPACE2", 10) == 0)
		find_swap(s, c, p);
	if (avail >= SBLOCK_UFS1 + SBLOCKSIZE) {
		memcpy(&sb.fs_magic, p + SBLOCK_UFS1 + offsetof(struct fs,
		    fs_magic), sizeof(sb.fs_magic));
		if (sb.fs_magic == FS_UFS1_MAGIC || sb.fs_magic == FS_UFS2_MAGIC)
			find_ffs(s, c, p + SBLOCK_UFS1);
	}
	if (avail >= SBLOCK_UFS2 + SBLOCKSIZE) {
		memcpy(&sb.fs_magic, p + SBLOCK_UFS2 + offsetof(struct fs,
		    fs_magic), sizeof(sb.fs_magic));
		if (sb.fs_magic == FS_UFS2_MAGIC)
			find_ffs(s, c, p + SBLOCK_UFS2);
	}
}

/* Reads from sector c as much as the buffer holds; the bytes read. */
static size_t
read_at(struct search *s, uint64_t c, size_t want)
{
	uint64_t left = (s->d->nsect - c) * s->src->secsize;

	if (want > s->bufsize)
		want = s->bufsize;
	if (want > left)
		want = (size_t)left;
	want -= want % s->src->secsize;
	if (want == 0 || dt_read(s->src, c, want / s->src->secsize,
	    s->buf) == -1)
		return 0;
	s->out->places++;
	return want;
}

static int
regions(const struct dt_disk *d, int whole, struct region *r)
{
	struct region t;
	int i, j, n = 0;

	if (whole || (d->table == DT_TAB_NONE && !d->haslabel)) {
		r[0].start = 0;
		r[0].end = d->nsect;
		return 1;
	}
	/* Not in the extended entry: recover writes entries 0 to 3. */
	for (i = 0; i < d->nofree && n < MAXREG; i++) {
		if (d->ofree[i].logical)
			continue;
		r[n].start = d->ofree[i].start;
		r[n].end = d->ofree[i].start + d->ofree[i].size;
		n++;
	}
	for (i = 0; i < d->nlfree && n < MAXREG; i++, n++) {
		r[n].start = d->lfree[i].start;
		r[n].end = d->lfree[i].start + d->lfree[i].size;
	}
	/* An OpenBSD partition with no disklabel: all of it. */
	if (d->obsd >= 0 && !d->haslabel && n < MAXREG) {
		r[n].start = d->outer[d->obsd].start;
		r[n].end = r[n].start + d->outer[d->obsd].size;
		n++;
	}
	for (i = 1; i < n; i++) {
		t = r[i];
		for (j = i; j > 0 && r[j - 1].start > t.start; j--)
			r[j] = r[j - 1];
		r[j] = t;
	}
	return n;
}

/* The GPT, when the disk shows none: its primary or its backup. */
static void
find_gpt(struct search *s)
{
	const struct dt_disk *d = s->d;
	struct dt_finds *out = s->out;
	struct dt_disk *g;
	struct dt_fs fs;
	struct disklabel l;
	char text[160];
	int i;

	if (d->table == DT_TAB_GPT || (g = calloc(1, sizeof(*g))) == NULL)
		return;
	g->secsize = d->secsize;
	g->nsect = d->nsect;
	if (dt_gpt_read(s->src, g) != 0 || g->nouter == 0) {
		free(g);
		return;
	}
	if (g->nwarn > 0 && strstr(g->warn[0], "primary GPT is damaged"))
		snprintf(text, sizeof(text), "%d entr%s; the primary header is "
		    "damaged, and the backup header in sector %llu holds them",
		    g->nouter, g->nouter == 1 ? "y" : "ies",
		    (unsigned long long)(d->nsect - 1));
	else
		snprintf(text, sizeof(text), "%d entr%s; the headers are good, "
		    "but sector 0 has no protective MBR", g->nouter,
		    g->nouter == 1 ? "y" : "ies");
	add(s, DT_FOUND_GPT, DT_FS_NONE, 1, d->nsect - 1, "", text, "");
	out->ngpt = 0;
	for (i = 0; i < g->nouter && i < 128; i++) {
		out->gpt[out->ngpt] = g->outer[i];
		out->gptfs[out->ngpt] = DT_FS_NONE;
		if (strcmp(g->outer[i].type, OPENBSD_GUID) == 0) {
			if (s->bufsize >= 2 * (size_t)d->secsize &&
			    g->outer[i].start + 1 < d->nsect &&
			    dt_read(s->src, g->outer[i].start + 1, 1, s->buf) ==
			    0 && dt_label_parse(s->buf, d->secsize, &l) == 0)
				out->gptfs[out->ngpt] = DT_FS_LABEL_FOUND;
		} else {
			dt_fs_probe(s->src, g->outer[i].start, g->outer[i].size,
			    &fs);
			out->gptfs[out->ngpt] = fs.kind;
		}
		out->ngpt++;
	}
	free(g);
}

static int
cmp_found(const void *a, const void *b)
{
	const struct dt_found *x = a, *y = b;

	if ((x->kind == DT_FOUND_GPT) != (y->kind == DT_FOUND_GPT))
		return x->kind == DT_FOUND_GPT ? -1 : 1;
	if (x->start != y->start)
		return x->start < y->start ? -1 : 1;
	return x->kind - y->kind;
}

/*
 * The quick search of d (read from src): the free space, or the whole disk.
 * cb, when not NULL, hears the sectors done of all, and the finds so far,
 * after each place; when it returns non-zero, the search stops. Returns
 * the number of finds, or -1 when there is no memory.
 */
int
dt_find(const struct dt_src *src, const struct dt_disk *d, int whole,
    dt_find_cb cb, void *arg, struct dt_finds *out)
{
	static const uint32_t aligns[] = { 0, 8192, 16384, 32768, 65536 };
	struct region r[MAXREG];
	struct search s;
	uint64_t step, total = 0, done = 0, k, c, a;
	size_t got;
	int i, j, n, off;

	memset(out, 0, sizeof(*out));
	out->whole = whole;
	s.src = src;
	s.d = d;
	s.out = out;
	s.bufsize = 64 * (size_t)src->secsize + PLACE_BYTES;
	s.bufsize = (s.bufsize + src->secsize - 1) / src->secsize *
	    src->secsize;
	if ((s.buf = malloc(s.bufsize)) == NULL)
		return -1;
	step = STEP_BYTES / src->secsize;
	if (step == 0)
		step = 1;
	n = regions(d, whole, r);
	for (i = 0; i < n; i++)
		total += r[i].end - r[i].start;
	out->looked = total;

	find_gpt(&s);
	for (i = 0; i < n && !out->stopped; i++) {
		/* The start of the free space, and its boundaries. */
		for (j = 0; j < (int)(sizeof(aligns) / sizeof(aligns[0])); j++) {
			a = aligns[j] / src->secsize;
			if (j > 0 && a <= 1)
				continue;
			c = j == 0 ? r[i].start : (r[i].start + a - 1) / a * a;
			if (c >= r[i].end || c % step == 0 ||
			    c % step == 63 || c % step == 64)
				continue;
			if (j > 0 && c == r[i].start)
				continue;
			if ((got = read_at(&s, c, PLACE_BYTES)) > 0)
				probe_place(&s, c, s.buf, got);
		}
		/* Each 1M boundary, with 63 and 64 sectors after it. */
		for (k = (r[i].start + step - 1) / step * step; k < r[i].end;
		    k += step) {
			got = read_at(&s, k, s.bufsize);
			for (off = 0; off <= 64 && got > 0; off += off == 0 ?
			    63 : 1) {
				c = k + off;
				if (c >= r[i].end || (size_t)off *
				    src->secsize >= got)
					break;
				probe_place(&s, c, s.buf + off * src->secsize,
				    got - off * src->secsize);
			}
			if (cb != NULL && cb(done + (k - r[i].start), total,
			    out->n, arg) != 0) {
				out->stopped = 1;
				break;
			}
		}
		/* A space that starts on no boundary: 63 and 64 of the first. */
		if (r[i].start % step != 0) {
			k = r[i].start / step * step;
			for (off = 63; off <= 64; off++) {
				c = k + off;
				if (c < r[i].start || c >= r[i].end)
					continue;
				if ((got = read_at(&s, c, PLACE_BYTES)) > 0)
					probe_place(&s, c, s.buf, got);
			}
		}
		done += r[i].end - r[i].start;
	}
	free(s.buf);
	if (cb != NULL && !out->stopped)
		cb(total, total, out->n, arg);
	qsort(out->f, out->n, sizeof(out->f[0]), cmp_found);
	return out->n;
}
