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
 * model.c: one disk, read into struct dt_disk (dt_disk_read), and the
 * checks of its layout (dt_disk_check), which do no I/O.
 *
 * Origins of a label partition (spike S0): the kernel adds non-OpenBSD
 * MBR and GPT partitions to the label as extra letters, and disklabel(8)
 * saves them. A letter that matches an MBR or GPT entry belongs to that
 * entry; a letter wholly outside the OpenBSD area that matches no entry
 * is stale.
 */
#include <sys/types.h>
#include <sys/disklabel.h>

#include <stdlib.h>
#include <string.h>

#include "disktool.h"

#define GUID_OPENBSD	"824CC7A0-36A8-11E3-890A-952519AD3F61"
#define FREE_MINBYTES	(1024 * 1024)

static int
overlap(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen)
{
	return alen > 0 && blen > 0 && a < b + blen && b < a + alen;
}

static void
find_openbsd(struct dt_disk *d)
{
	struct dt_outer *o;
	int i, n = 0;

	d->obsd = -1;
	for (i = 0; i < d->nouter; i++) {
		o = &d->outer[i];
		if ((d->table == DT_TAB_MBR && o->mbrtype == 0xa6) ||
		    (d->table == DT_TAB_GPT && strcmp(o->type, GUID_OPENBSD) ==
		    0)) {
			if (n++ == 0) {
				d->obsd = i;
				o->openbsd = 1;
			}
		}
	}
	if (n > 1)
		dt_warn(d, "%d OpenBSD partitions; only the first one holds "
		    "the disklabel", n);
}

int
dt_disk_read(const struct dt_src *src, struct dt_disk *d)
{
	struct dt_part *p;
	uint8_t *s0;
	const char *why;
	int i;

	memset(d, 0, sizeof(*d));
	dt_strlcpy(d->name, src->name, sizeof(d->name));
	d->image = src->image;
	d->secsize = src->secsize;
	d->nsect = src->nsect;
	d->obsd = -1;
	if ((s0 = malloc(src->secsize)) == NULL)
		return -1;
	if (dt_read(src, 0, 1, s0) == -1) {
		free(s0);
		return -1;
	}
	if (dt_mbr_valid(s0)) {
		if (dt_mbr_protective(s0, src->nsect, &why)) {
			if (dt_gpt_read(src, d) != 0) {
				d->nouter = 0;
				dt_mbr_read(src, s0, d);
			}
		} else {
			dt_mbr_read(src, s0, d);
			if (why != NULL)
				dt_warn(d, "%s; OpenBSD reads the MBR and ignores "
				    "any GPT", why);
		}
	} else {
		d->table = DT_TAB_NONE;
		if (src->nsect > 1 && dt_read(src, 1, 1, s0) == 0 &&
		    memcmp(s0, "EFI PART", 8) == 0)
			dt_warn(d, "sector 1 has a GPT header, but sector 0 has "
			    "no MBR signature");
	}
	free(s0);

	find_openbsd(d);
	/* biosboot: "OpenBSD" after the jump, and 55AA (installboot). */
	if (d->obsd >= 0 && d->outer[d->obsd].start < src->nsect &&
	    (s0 = malloc(src->secsize)) != NULL) {
		d->biosboot = dt_read(src, d->outer[d->obsd].start, 1, s0) ==
		    0 && memcmp(s0 + 3, "OpenBSD", 7) == 0 && s0[510] == 0x55 &&
		    s0[511] == 0xaa;
		free(s0);
	}
	dt_label_read(src, d);
	if (!d->haslabel) {
		if (d->obsd >= 0) {
			d->bstart = d->outer[d->obsd].start;
			d->bend = d->bstart + d->outer[d->obsd].size;
		} else if (d->table == DT_TAB_NONE) {
			d->bstart = 0;
			d->bend = d->nsect;
		}
	}

	for (i = 0; i < d->nouter; i++)
		if (!d->outer[i].extended && !d->outer[i].openbsd)
			dt_fs_probe(src, d->outer[i].start, d->outer[i].size,
			    &d->outerfs[i]);
	for (i = 0; i < d->npart; i++) {
		p = &d->part[i];
		if (p->letter == 0 || p->size == 0)
			continue;
		if (p->letter == 'c' && p->fstype == FS_UNUSED)
			continue;
		dt_fs_probe(src, p->off, p->size, &p->fs);
		if (p->fstype == FS_RAID)
			dt_sr_probe(src, p->off, p->size, &p->sr);
	}
	d->nwarn_read = d->nwarn;
	return 0;
}

struct ival {
	uint64_t	start;
	uint64_t	end;
};

static void
sort_ivals(struct ival *v, int n)
{
	struct ival t;
	int i, j;

	for (i = 1; i < n; i++) {
		t = v[i];
		for (j = i; j > 0 && v[j - 1].start > t.start; j--)
			v[j] = v[j - 1];
		v[j] = t;
	}
}

/* Gaps of at least FREE_MINBYTES in [lo, hi) that no interval covers. */
static int
find_free(struct ival *v, int n, uint64_t lo, uint64_t hi, uint32_t secsize,
    struct dt_free *out, int max)
{
	uint64_t cur = lo, min = FREE_MINBYTES / secsize;
	int i, nout = 0;

	if (min == 0)
		min = 1;
	sort_ivals(v, n);
	for (i = 0; i <= n; i++) {
		uint64_t s = i < n ? v[i].start : hi;
		uint64_t e = i < n ? v[i].end : hi;

		if (s > hi)
			s = hi;
		if (s > cur && s - cur >= min && nout < max) {
			out[nout].start = cur;
			out[nout].size = s - cur;
			out[nout].logical = 0;
			nout++;
		}
		if (e > cur)
			cur = e;
	}
	return nout;
}

/*
 * The free space in the extended entry: not its first sector (the first
 * EBR), the logical entries, or their EBRs (Phase 15).
 */
static void
logical_free(struct dt_disk *d)
{
	struct ival v[2 * DT_MAXOUTER + 1];
	const struct dt_outer *e, *o;
	uint64_t hi;
	int i, k, n = 0, x;

	if ((x = dt_ext_slot(d)) == -1 || d->nofree >= DT_MAXFREE)
		return;
	e = &d->outer[x];
	v[n].start = e->start;
	v[n].end = e->start + 1;
	n++;
	for (i = 0; i < d->nouter; i++) {
		if (!dt_logical(d, i))
			continue;
		o = &d->outer[i];
		if (o->start < e->start || o->start + o->size > e->start +
		    e->size)
			dt_warn(d, "MBR entry %d (logical) is not inside the "
			    "extended entry", o->index);
		v[n].start = o->ebr;
		v[n].end = o->ebr + 1;
		n++;
		v[n].start = o->start;
		v[n].end = o->start + o->size;
		n++;
	}
	hi = e->start + e->size < d->nsect ? e->start + e->size : d->nsect;
	k = find_free(v, n, e->start, hi, d->secsize, d->ofree + d->nofree,
	    DT_MAXFREE - d->nofree);
	for (i = 0; i < k; i++)
		d->ofree[d->nofree + i].logical = 1;
	d->nofree += k;
}

static void
check_outer(struct dt_disk *d)
{
	struct dt_outer *a, *b;
	const char *what = d->table == DT_TAB_GPT ? "GPT" : "MBR";
	struct ival v[DT_MAXOUTER];
	uint64_t lo, hi;
	int i, j, n = 0;

	for (i = 0; i < d->nouter; i++) {
		a = &d->outer[i];
		if (a->size > d->nsect || a->start > d->nsect - a->size)
			dt_warn(d, "%s entry %d goes past the end of the disk",
			    what, a->index);
		for (j = i + 1; j < d->nouter; j++) {
			b = &d->outer[j];
			/* A logical partition lies inside its extended one. */
			if ((a->extended && b->index >= 4) ||
			    (b->extended && a->index >= 4))
				continue;
			/* In a hybrid MBR the 0xEE entry covers the others. */
			if (d->table == DT_TAB_MBR &&
			    (a->mbrtype == 0xee || b->mbrtype == 0xee))
				continue;
			if (overlap(a->start, a->size, b->start, b->size))
				dt_warn(d, "%s entries %d and %d overlap", what,
				    a->index, b->index);
		}
		if (a->index < 4 || d->table == DT_TAB_GPT || a->extended)
			if (n < DT_MAXOUTER) {
				v[n].start = a->start;
				v[n].end = a->start + a->size;
				n++;
			}
	}
	if (d->table == DT_TAB_NONE)
		return;
	if (d->table == DT_TAB_GPT) {
		lo = d->gpt_first;
		hi = d->gpt_last + 1;
	} else {
		lo = 1;
		hi = d->nsect;
	}
	if (hi > d->nsect)
		hi = d->nsect;
	d->nofree = find_free(v, n, lo, hi, d->secsize, d->ofree, DT_MAXFREE);
	logical_free(d);
}

static void
check_label(struct dt_disk *d)
{
	struct dt_part *p, *q;
	struct dt_outer *o;
	struct ival v[DT_MAXPART];
	int i, j, n = 0, k;
	size_t len;

	if (d->bstart > d->bend || d->bend > d->nsect)
		dt_warn(d, "the OpenBSD area %llu to %llu does not fit the disk",
		    (unsigned long long)d->bstart, (unsigned long long)d->bend);
	p = &d->part['c' - 'a'];
	if (d->npart > 'c' - 'a' && p->letter == 'c' && p->off == 0 &&
	    p->size < d->nsect)
		dt_warn(d, "c ends at sector %llu, before the end of the disk "
		    "(%llu): the disk may have grown",
		    (unsigned long long)(p->size - 1),
		    (unsigned long long)(d->nsect - 1));
	if (d->obsd >= 0) {
		o = &d->outer[d->obsd];
		if (d->bstart < o->start || d->bend > o->start + o->size)
			dt_warn(d, "the OpenBSD area %llu to %llu is not inside "
			    "the OpenBSD partition %llu to %llu",
			    (unsigned long long)d->bstart,
			    (unsigned long long)d->bend,
			    (unsigned long long)o->start,
			    (unsigned long long)(o->start + o->size));
	}

	for (i = 0; i < d->npart; i++) {
		p = &d->part[i];
		if (p->letter == 0 || p->letter == 'c')
			continue;
		if (p->size > d->nsect || p->off > d->nsect - p->size)
			p->issues |= DT_ISS_PASTEND;
		for (k = 0; k < d->nouter; k++) {
			o = &d->outer[k];
			if (!o->openbsd && !o->extended && o->start == p->off &&
			    o->size == p->size) {
				p->origin = DT_FROM_OUTER;
				p->outer = k;
				if (o->letter == 0)
					o->letter = p->letter;
				break;
			}
		}
		if (p->origin == DT_FROM_OUTER)
			continue;
		if (!overlap(p->off, p->size, d->bstart, d->bend - d->bstart)) {
			p->origin = DT_STALE;
			p->issues |= DT_ISS_OUTSIDE;
		} else if (p->off < d->bstart || p->off + p->size > d->bend)
			p->issues |= DT_ISS_OUTSIDE;
		if (p->origin == DT_OWN && n < DT_MAXPART) {
			v[n].start = p->off;
			v[n].end = p->off + p->size;
			n++;
		}
	}

	/* Space under c is not free when c holds data or is in use. */
	p = &d->part['c' - 'a'];
	if (d->npart > 'c' - 'a' && p->letter == 'c' && n < DT_MAXPART &&
	    (p->fs.kind != DT_FS_NONE || p->use != 0)) {
		v[n].start = p->off;
		v[n].end = p->off + p->size;
		n++;
	}

	/* Overlaps between letters, and with letters in use. */
	for (i = 0; i < d->npart; i++) {
		p = &d->part[i];
		if (p->letter == 0 || p->letter == 'c')
			continue;
		for (j = 0; j < d->npart; j++) {
			q = &d->part[j];
			if (j == i || q->letter == 0 ||
			    !overlap(p->off, p->size, q->off, q->size))
				continue;
			if (q->use != 0) {
				p->issues |= DT_ISS_INUSE;
				if (p->busy == 0)
					p->busy = q->letter;
			}
			if (q->letter == 'c') {
				if (q->fs.kind != DT_FS_NONE)
					p->issues |= DT_ISS_ONC;
				continue;
			}
			p->issues |= DT_ISS_OVERLAP;
			len = strlen(p->overlaps);
			if (len < DT_MAXPART) {
				p->overlaps[len] = (char)q->letter;
				p->overlaps[len + 1] = '\0';
			}
		}
	}
	if (d->bend > d->bstart)
		d->nlfree = find_free(v, n, d->bstart, d->bend > d->nsect ?
		    d->nsect : d->bend, d->secsize, d->lfree, DT_MAXFREE);
}

/*
 * Checks the layout. It can run again on a changed model (the preview):
 * it first clears all that it finds, and its own warnings.
 */
void
dt_disk_check(struct dt_disk *d)
{
	struct dt_part *p;
	int i;

	if (d->nwarn > d->nwarn_read)
		d->nwarn = d->nwarn_read;
	d->nofree = d->nlfree = 0;
	for (i = 0; i < d->nouter; i++)
		d->outer[i].letter = 0;
	for (i = 0; i < d->npart; i++) {
		p = &d->part[i];
		p->origin = DT_OWN;
		p->outer = -1;
		p->issues = 0;
		p->overlaps[0] = '\0';
		p->busy = 0;
	}
	check_outer(d);
	if (d->haslabel)
		check_label(d);
}
