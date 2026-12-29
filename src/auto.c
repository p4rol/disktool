/*
 * Copyright (c) 1997-2000 Todd C. Miller <millert@openbsd.org>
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
 * auto.c: the automatic layout of disklabel(8) (-A, and "A" in -E), the
 * layout that the installer gives a root disk. The rules are those of
 * editor_allocspace() and the functions under it in sbin/disklabel/editor.c
 * of OpenBSD 8.0 (revision 1.428), with no I/O: the screen and apply -n
 * must show the layout before the tables are on the disk, and disklabel -A
 * reads them from the disk. tests/root/test_auto.sh compares the two on
 * vnd(4) disks of many sizes.
 *
 * Sizes in the tables are in blocks of 512 bytes (DEV_BSIZE), as in
 * editor.c; offsets and sizes in the label are in sectors.
 */
#include <sys/types.h>
#include <sys/disklabel.h>

#include <string.h>

#include "disktool.h"

#define BSIZE512	512ULL
#define MEG(x)		((uint64_t)(x) * 1024ULL * (1024 / BSIZE512))
#define GIG(x)		(MEG(x) * 1024ULL)
#define MAXBSIZE64	(64 * 1024)	/* MAXBSIZE of <sys/param.h> */
#define RAW		2		/* c */
#define ROUNDUP(s, a)	((((s) + (a) - 1) / (a)) * (a))
#define ROUNDDOWN(s, a)	(((s) / (a)) * (a))

struct space {
	uint64_t	 minsz;		/* blocks */
	uint64_t	 maxsz;
	int		 rate;		/* % of the extra space */
	const char	*mp;
};

/* editor.c, alloc_big: swap and /var change with the RAM. */
static const struct space alloc_big[] = {
	{  MEG(150),         GIG(1),   5, "/"		},
	{   MEG(80),       MEG(256),  10, "swap"	},
	{  MEG(120),         GIG(4),   8, "/tmp"	},
	{   MEG(80),         GIG(4),  13, "/var"	},
	{ MEG(1500),        GIG(30),  10, "/usr"	},
	{  MEG(384),         GIG(1),   3, "/usr/X11R6"	},
	{    GIG(1),        GIG(20),  15, "/usr/local"	},
	{    GIG(2),         GIG(5),   2, "/usr/src"	},
	{    GIG(8),        GIG(10),   4, "/usr/obj"	},
	{    GIG(1),       GIG(300),  30, "/home"	}
};

static const struct space alloc_medium[] = {
	{  MEG(800),         GIG(2),   5, "/"		},
	{   MEG(80),       MEG(256),  10, "swap"	},
	{ MEG(1300),         GIG(3),  78, "/usr"	},
	{  MEG(256),         GIG(2),   7, "/home"	}
};

static const struct space alloc_small[] = {
	{  MEG(700),         GIG(4),  95, "/"		},
	{    MEG(1),       MEG(256),   5, "swap"	}
};

static const struct space alloc_stupid[] = {
	{    MEG(1),      MEG(2048), 100, "/"		}
};

static const struct {
	const struct space	*table;
	int			 sz;
} alloc_table[] = {
	{ alloc_big, 10 },
	{ alloc_medium, 4 },
	{ alloc_small, 2 },
	{ alloc_stupid, 1 }
};

/* The label as editor.c sees it: c and the letters of MBR or GPT entries. */
struct lab {
	uint32_t	 secsize;
	uint64_t	 start;		/* starting_sector, ending_sector */
	uint64_t	 end;
	uint64_t	 off[DT_MAXPART];
	uint64_t	 size[DT_MAXPART];
	uint8_t		 fstype[DT_MAXPART];
	uint8_t		 fragblock[DT_MAXPART];
	uint16_t	 cpg[DT_MAXPART];
	const char	*mp[DT_MAXPART];
};

struct chunk {
	uint64_t	 start;
	uint64_t	 stop;
};

static uint64_t
blk2sec(const struct lab *l, uint64_t blk)
{
	return blk / (l->secsize / BSIZE512);
}

static uint64_t
sec2blk(const struct lab *l, uint64_t sec)
{
	return sec * (l->secsize / BSIZE512);
}

/*
 * The free chunks of the OpenBSD area, as free_chunks(): the partitions
 * in use, but ignore, sorted by offset (a stable sort, like mergesort).
 * The list ends with {0, 0}.
 */
static void
free_chunks(const struct lab *l, int ignore, struct chunk *chunks)
{
	int spp[DT_MAXPART], i, k, n = 0, nc = 0;
	uint64_t start, stop;

	for (i = 0; i < DT_MAXPART; i++) {
		if (i == ignore || l->fstype[i] == FS_UNUSED || l->size[i] == 0)
			continue;
		for (k = n; k > 0 && l->off[spp[k - 1]] > l->off[i]; k--)
			spp[k] = spp[k - 1];
		spp[k] = i;
		n++;
	}
	if (n == 0) {
		chunks[0].start = l->start;
		chunks[0].stop = l->end;
		chunks[1].start = chunks[1].stop = 0;
		return;
	}
	if (l->off[spp[0]] > l->start) {
		chunks[0].start = l->start;
		chunks[0].stop = l->off[spp[0]];
		nc++;
	}
	for (i = 0; i < n; i++) {
		start = l->off[spp[i]] + l->size[spp[i]];
		if (start < l->start)
			start = l->start;
		else if (start > l->end)
			start = l->end;
		if (i + 1 < n)
			stop = l->off[spp[i + 1]];
		else
			stop = l->end;
		if (stop < l->start)
			stop = l->start;
		else if (stop > l->end)
			stop = l->end;
		if (start < stop) {
			chunks[nc].start = start;
			chunks[nc].stop = stop;
			nc++;
		}
	}
	chunks[nc].start = chunks[nc].stop = 0;
}

static uint64_t
countfree(const struct lab *l)
{
	struct chunk ch[DT_MAXPART + 2], *c;
	uint64_t n = 0;

	free_chunks(l, -1, ch);
	for (c = ch; c->start != 0 || c->stop != 0; c++)
		n += c->stop - c->start;
	return n;
}

/* alignpartition() with ROUND_OFFSET_UP | ROUND_SIZE_DOWN | ROUND_SIZE_OVERLAP. */
static int
alignpartition(struct lab *l, int i, uint64_t startalign, uint64_t stopalign)
{
	struct chunk ch[DT_MAXPART + 2], *c;
	uint64_t start, stop, maxstop;

	start = ROUNDUP(l->off[i], startalign);
	free_chunks(l, i, ch);
	for (c = ch; c->start != 0 || c->stop != 0; c++)
		if (start >= c->start && start < c->stop)
			break;
	if (c->stop == 0)
		return -1;
	maxstop = ROUNDDOWN(l->end, stopalign);
	stop = ROUNDDOWN(l->off[i] + l->size[i], stopalign);
	if (stop > maxstop)
		stop = maxstop;
	if (stop <= start)
		return -1;
	l->size[i] = stop - start;
	l->off[i] = start;
	return 0;
}

/* set_fragblock(): the fragment and block size of a new FFS, aligned. */
static int
set_fragblock(struct lab *l, int i)
{
	uint64_t bytes, offalign, sizealign, ooff = l->off[i], osize = l->size[i];
	uint32_t fsize = 2048, frag = 8;

	if (l->fstype[i] != FS_BSDFFS)
		return 0;
	if (l->cpg[i] == 0)
		l->cpg[i] = 1;
	bytes = l->size[i] * l->secsize;
	if (bytes > 128ULL * 1024 * 1024 * 1024)
		fsize *= 2;
	if (bytes > 512ULL * 1024 * 1024 * 1024)
		fsize *= 2;
	if (fsize < l->secsize)
		fsize = l->secsize;
	if (fsize > MAXBSIZE64 / frag)
		fsize = MAXBSIZE64 / frag;
	l->fragblock[i] = DISKLABELV1_FFS_FRAGBLOCK(fsize, frag);
	sizealign = (uint64_t)frag * fsize / l->secsize;
	offalign = l->off[i] != l->start ? sizealign : 1;
	if (alignpartition(l, i, offalign, sizealign) == -1) {
		l->off[i] = ooff;
		l->size[i] = osize;
		return -1;
	}
	return 0;
}

/* allocate_diskchunk(): the largest free chunk, cut to maxsz. */
static int
diskchunk(const struct lab *l, const struct space *sa, struct chunk *out)
{
	struct chunk ch[DT_MAXPART + 2], *c, largest = { 0, 0 };
	uint64_t maxstop;

	free_chunks(l, -1, ch);
	for (c = ch; c->start != 0 || c->stop != 0; c++)
		if (c->stop - c->start > largest.stop - largest.start)
			largest = *c;
	maxstop = largest.start + blk2sec(l, sa->maxsz);
	if (maxstop > largest.stop)
		maxstop = largest.stop;
	if (maxstop < largest.stop)
		largest.stop = maxstop;
	if (largest.stop - largest.start < blk2sec(l, sa->minsz))
		return -1;
	*out = largest;
	return 0;
}

/* allocate_partition(): the first free letter, in the largest chunk. */
static int
allocate_partition(struct lab *l, const struct space *sa)
{
	struct chunk c;
	int i;

	for (i = 0; i < DT_MAXPART; i++) {
		if (i == RAW)
			continue;
		if (l->size[i] == 0 || l->fstype[i] == FS_UNUSED)
			break;
	}
	if (i == DT_MAXPART || diskchunk(l, sa, &c) == -1)
		return -1;
	if (strcmp(sa->mp, "swap") == 0)
		l->fstype[i] = FS_SWAP;
	else if (sa->mp[0] == '/')
		l->fstype[i] = FS_BSDFFS;
	else
		return -1;
	l->size[i] = c.stop - c.start;
	l->off[i] = c.start;
	if (l->fstype[i] == FS_BSDFFS && l->size[i] > 0) {
		l->mp[i] = sa->mp;
		if (set_fragblock(l, i) == -1)
			return -1;
	}
	return 0;
}

/* allocate_physmemincr(): swap and /var grow with the RAM. */
static void
physmemincr(struct space *sa, uint64_t physmem)
{
	uint64_t memblks;

	if (physmem == 0)
		return;
	memblks = physmem / BSIZE512;
	if (strcmp(sa->mp, "swap") == 0) {
		if (memblks < MEG(256))
			sa->minsz = sa->maxsz = 2 * memblks;
		else
			sa->maxsz += memblks;
	} else if (strcmp(sa->mp, "/var") == 0)
		sa->maxsz += 2 * memblks;
}

/* allocate_space(): one table, or -1 when the area is too small for it. */
static int
allocate_space(struct lab *l, int t, uint64_t physmem)
{
	struct space sa[DT_MAXPART];
	uint64_t maxsz, xtrablks;
	int i, n = alloc_table[t].sz;

	xtrablks = sec2blk(l, countfree(l));
	for (i = 0; i < n; i++) {
		sa[i] = alloc_table[t].table[i];
		if (t == 0)
			physmemincr(&sa[i], physmem);
		if (xtrablks < sa[i].minsz)
			return -1;
		xtrablks -= sa[i].minsz;
	}
	sa[n - 1].rate = 100;
	for (i = 0; i < n; i++) {
		if (sa[i].rate == 100)
			maxsz = sa[i].minsz + xtrablks;
		else
			maxsz = sa[i].minsz + (xtrablks / 100) * sa[i].rate;
		if (maxsz < sa[i].maxsz)
			sa[i].maxsz = maxsz;
		if (allocate_partition(l, &sa[i]) == -1)
			return -1;
	}
	return 0;
}

/*
 * The automatic layout of the OpenBSD area of d, for physmem bytes of RAM
 * (0: as disklabel does with no RAM size, swap and /var do not grow). d
 * has only c and the letters of entries. On success, out[] has the new
 * partitions (letter, offset, size, fstype, fragblock, cpg, mount point),
 * *n of them, and *table says which layout: 0 for large disks (10
 * partitions), 1 medium, 2 small, 3 one partition. -1: the area is too
 * small even for one partition of 1M.
 */
int
dt_auto_layout(const struct dt_disk *d, uint64_t physmem,
    struct dt_part *out, int *n, int *table)
{
	struct lab base, l;
	const struct dt_part *p;
	int i, t;

	memset(&base, 0, sizeof(base));
	base.secsize = d->secsize;
	base.start = d->bstart;
	base.end = d->bend;
	for (i = 0; i < d->npart && i < DT_MAXPART; i++) {
		p = &d->part[i];
		if (p->letter == 0 || i == RAW)
			continue;
		base.off[i] = p->off;
		base.size[i] = p->size;
		base.fstype[i] = p->fstype;
		base.fragblock[i] = p->fragblock;
		base.cpg[i] = p->cpg;
	}
	for (t = 0; t < 4; t++) {
		l = base;
		if (allocate_space(&l, t, physmem) == 0)
			break;
	}
	if (t == 4)
		return -1;
	*n = 0;
	for (i = 0; i < DT_MAXPART; i++) {
		if (i == RAW || l.fstype[i] == FS_UNUSED || l.size[i] == 0 ||
		    base.fstype[i] != FS_UNUSED)
			continue;
		memset(&out[*n], 0, sizeof(out[0]));
		out[*n].letter = 'a' + i;
		out[*n].off = l.off[i];
		out[*n].size = l.size[i];
		out[*n].fstype = l.fstype[i];
		out[*n].fragblock = l.fragblock[i];
		out[*n].cpg = l.cpg[i];
		out[*n].outer = -1;
		if (l.mp[i] != NULL)
			dt_strlcpy(out[*n].mount, l.mp[i], sizeof(out[0].mount));
		(*n)++;
	}
	*table = t;
	return 0;
}
