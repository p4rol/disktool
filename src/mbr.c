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
 * mbr.c: the MBR in sector 0, and the chain of extended boot records
 * that holds the logical partitions.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disktool.h"

#define MBR_PARTOFF	446
#define MBR_NPART	4
#define MBR_MAXEBR	128

static int
is_extended(uint8_t t)
{
	return t == 0x05 || t == 0x0f || t == 0x85;
}

int
dt_mbr_isext(uint8_t t)
{
	return is_extended(t);
}

int
dt_mbr_valid(const uint8_t *s0)
{
	return dt_le16(s0 + 510) == 0xaa55;
}

/*
 * The kernel's rule (gpt_chk_mbr in subr_disk.c): the disk is GPT only when
 * exactly one MBR entry is in use, its type is 0xEE, it starts at sector 1
 * and its size is at most nsect - 1 or 0xffffffff.  Returns 1 when the MBR
 * meets this rule.  Otherwise returns 0 and sets *why to the reason when
 * the MBR has a 0xEE entry (NULL when it has none).
 */
int
dt_mbr_protective(const uint8_t *s0, uint64_t nsect, const char **why)
{
	const uint8_t *p;
	uint32_t size;
	int i, used = 0, ee = 0, good = 0;

	*why = NULL;
	for (i = 0; i < MBR_NPART; i++) {
		p = s0 + MBR_PARTOFF + 16 * i;
		if (p[4] == 0)
			continue;
		used++;
		if (p[4] != 0xee)
			continue;
		ee++;
		size = dt_le32(p + 12);
		if (dt_le32(p + 8) != 1)
			*why = "the 0xEE entry does not start at sector 1";
		else if (size != 0xffffffffU && size > nsect - 1)
			*why = "the 0xEE entry is larger than the disk";
		else
			good++;
	}
	if (used == 1 && good == 1)
		return 1;
	if (ee > 0 && used > ee)
		*why = "the MBR has other entries beside the 0xEE entry "
		    "(a hybrid MBR)";
	else if (ee > 1)
		*why = "the MBR has more than one 0xEE entry";
	return 0;
}

static struct dt_outer *
add_entry(struct dt_disk *d, int index, uint8_t type, uint64_t start,
    uint64_t size, int active)
{
	struct dt_outer *o;

	if (d->nouter >= DT_MAXOUTER) {
		dt_warn(d, "more than %d entries in the MBR; the rest are "
		    "not shown", DT_MAXOUTER);
		return NULL;
	}
	o = &d->outer[d->nouter++];
	memset(o, 0, sizeof(*o));
	o->index = index;
	o->mbrtype = type;
	o->start = start;
	o->size = size;
	o->active = active;
	o->extended = is_extended(type);
	return o;
}

static void
walk_ebr(const struct dt_src *src, struct dt_disk *d, uint64_t ext_start,
    int *next_index)
{
	uint64_t ebr = ext_start, next;
	struct dt_outer *o;
	const uint8_t *e0, *e1;
	uint8_t *buf;
	int n;

	if ((buf = malloc(src->secsize)) == NULL)
		return;
	for (n = 0; n < MBR_MAXEBR; n++) {
		if (dt_read(src, ebr, 1, buf) == -1) {
			dt_warn(d, "cannot read the extended boot record at "
			    "sector %llu", (unsigned long long)ebr);
			break;
		}
		if (!dt_mbr_valid(buf)) {
			dt_warn(d, "the extended boot record at sector %llu has "
			    "no signature", (unsigned long long)ebr);
			break;
		}
		e0 = buf + MBR_PARTOFF;
		e1 = e0 + 16;
		if (e0[4] != 0 && dt_le32(e0 + 12) != 0 &&
		    (o = add_entry(d, (*next_index)++, e0[4],
		    ebr + dt_le32(e0 + 8), dt_le32(e0 + 12),
		    e0[0] == 0x80)) != NULL)
			o->ebr = ebr;
		if (!is_extended(e1[4]) || dt_le32(e1 + 12) == 0)
			break;
		next = ext_start + dt_le32(e1 + 8);
		if (next <= ebr) {
			dt_warn(d, "the extended boot records at sector %llu "
			    "point back; the chain stops there",
			    (unsigned long long)ebr);
			break;
		}
		ebr = next;
	}
	if (n == MBR_MAXEBR)
		dt_warn(d, "more than %d extended boot records; the rest are "
		    "not shown", MBR_MAXEBR);
	free(buf);
}

/* Fills d->outer from the MBR in s0 (sector 0) and its logical partitions. */
int
dt_mbr_read(const struct dt_src *src, const uint8_t *s0, struct dt_disk *d)
{
	const uint8_t *p;
	struct dt_outer *o;
	int i, next_index = MBR_NPART;

	d->table = DT_TAB_MBR;
	for (i = 0; i < MBR_NPART; i++) {
		p = s0 + MBR_PARTOFF + 16 * i;
		if (p[4] == 0 && dt_le32(p + 8) == 0 && dt_le32(p + 12) == 0)
			continue;
		o = add_entry(d, i, p[4], dt_le32(p + 8), dt_le32(p + 12),
		    p[0] == 0x80);
		if (o != NULL && o->extended)
			o->ebr = o->start;
		if (o != NULL && o->extended && o->size > 0)
			walk_ebr(src, d, o->start, &next_index);
	}
	return 0;
}

/*
 * The chain of logical entries (Phase 15). The first extended boot record
 * (EBR) is at the start of the extended entry; each other one is before
 * its logical entry and after the logical entry before it. Its first
 * entry counts from the EBR itself, and its link to the next EBR counts
 * from the start of the extended entry.
 */

static int fail(char *, size_t, const char *, ...)
    __attribute__((__format__(__printf__, 3, 4)));

static int
fail(char *err, size_t esize, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(err, esize, fmt, ap);
	va_end(ap);
	return -1;
}

static void
put32(uint8_t *p, uint32_t v)
{
	p[0] = v & 0xff;
	p[1] = (v >> 8) & 0xff;
	p[2] = (v >> 16) & 0xff;
	p[3] = (v >> 24) & 0xff;
}

/* The slot of the extended entry in the MBR, or -1. */
int
dt_ext_slot(const struct dt_disk *d)
{
	int i;

	if (d->table != DT_TAB_MBR)
		return -1;
	for (i = 0; i < d->nouter; i++)
		if (d->outer[i].index < MBR_NPART && d->outer[i].extended)
			return i;
	return -1;
}

/* Is slot i a logical entry? */
int
dt_logical(const struct dt_disk *d, int i)
{
	return d->table == DT_TAB_MBR && i >= 0 && i < d->nouter &&
	    d->outer[i].index >= MBR_NPART;
}

/* The slots of the logical entries, by their start: returns how many. */
int
dt_logical_order(const struct dt_disk *d, int *idx, int max)
{
	int i, j, t, n = 0;

	for (i = 0; i < d->nouter && n < max; i++)
		if (dt_logical(d, i))
			idx[n++] = i;
	for (i = 1; i < n; i++) {
		t = idx[i];
		for (j = i; j > 0 && d->outer[idx[j - 1]].start >
		    d->outer[t].start; j--)
			idx[j] = idx[j - 1];
		idx[j] = t;
	}
	return n;
}

/*
 * Why disktool may not change the chain as it is, or NULL: the rules
 * above, with the entries numbered in the order of the disk.
 */
const char *
dt_logical_bad(const struct dt_disk *d)
{
	static char why[128];
	const struct dt_outer *e, *o, *p;
	int idx[DT_MAXOUTER], i, n, x, next = 0;

	if (d->table != DT_TAB_MBR)
		return NULL;
	for (i = 0; i < d->nouter; i++)
		if (d->outer[i].index < MBR_NPART && d->outer[i].extended)
			next++;
	if (next > 1)
		return "the MBR has more than one extended entry";
	n = dt_logical_order(d, idx, DT_MAXOUTER);
	if (n == 0)
		return NULL;
	if ((x = dt_ext_slot(d)) == -1)
		return "the logical entries have no extended entry";
	e = &d->outer[x];
	for (i = 0; i < n; i++) {
		o = &d->outer[idx[i]];
		p = i > 0 ? &d->outer[idx[i - 1]] : NULL;
		if (o->index != MBR_NPART + i) {
			snprintf(why, sizeof(why), "%s", "the chain does not "
			    "hold the logical entries in the order of the "
			    "disk");
			return why;
		}
		if (o->start <= e->start || o->size > e->start + e->size ||
		    o->start > e->start + e->size - o->size) {
			snprintf(why, sizeof(why), "logical entry %d is not "
			    "inside the extended entry", o->index);
			return why;
		}
		if ((p == NULL && o->ebr != e->start) || (p != NULL &&
		    (o->ebr < p->start + p->size || o->ebr >= o->start))) {
			snprintf(why, sizeof(why), "the extended boot record "
			    "of logical entry %d is not between it and the "
			    "entry before it", o->index);
			return why;
		}
	}
	return NULL;
}

/*
 * After a change: numbers the logical entries in the order of the disk
 * and gives each one the sector of its EBR. An EBR stays where it is
 * while that is allowed; else it goes in the sector before its entry.
 */
int
dt_logical_fix(struct dt_disk *d, char *err, size_t esize)
{
	struct dt_outer *e, *o, *p;
	int idx[DT_MAXOUTER], k, n, x;

	n = dt_logical_order(d, idx, DT_MAXOUTER);
	if (n == 0)
		return 0;
	if ((x = dt_ext_slot(d)) == -1)
		return fail(err, esize, "%s", "a logical entry needs an "
		    "extended entry");
	e = &d->outer[x];
	for (k = 0; k < n; k++) {
		o = &d->outer[idx[k]];
		o->index = MBR_NPART + k;
		if (o->start <= e->start || o->size > e->start + e->size ||
		    o->start > e->start + e->size - o->size)
			return fail(err, esize, "logical entry %d (sectors %llu "
			    "to %llu) is not inside the extended entry (sectors "
			    "%llu to %llu)", o->index,
			    (unsigned long long)o->start,
			    (unsigned long long)(o->start + o->size - 1),
			    (unsigned long long)e->start,
			    (unsigned long long)(e->start + e->size - 1));
		if (k == 0) {
			o->ebr = e->start;
			continue;
		}
		p = &d->outer[idx[k - 1]];
		if (o->ebr < p->start + p->size || o->ebr >= o->start)
			o->ebr = o->start - 1;
		if (o->ebr < p->start + p->size)
			return fail(err, esize, "logical entry %d needs sector "
			    "%llu, before it, for its extended boot record, and "
			    "logical entry %d uses that sector", o->index,
			    (unsigned long long)o->ebr, p->index);
	}
	return 0;
}

/*
 * The sectors that logical slot i may use, with the sector of its EBR
 * before it: *lo to *hi - 1. The first entry has its EBR at the start of
 * the extended entry; the others need the sector before them.
 */
void
dt_logical_room(const struct dt_disk *d, int i, uint64_t *lo, uint64_t *hi)
{
	const struct dt_outer *e;
	int idx[DT_MAXOUTER], k, n, x;

	*lo = *hi = 0;
	if ((x = dt_ext_slot(d)) == -1)
		return;
	e = &d->outer[x];
	n = dt_logical_order(d, idx, DT_MAXOUTER);
	for (k = 0; k < n && idx[k] != i; k++)
		;
	if (k == n)
		return;
	*lo = k == 0 ? e->start + 1 : d->outer[idx[k - 1]].start +
	    d->outer[idx[k - 1]].size + 1;
	*hi = k + 1 < n ? d->outer[idx[k + 1]].ebr : e->start + e->size;
}

/* Is sector s an EBR of the chain in d? */
int
dt_ebr_in(const struct dt_disk *d, uint64_t s)
{
	int i;

	if (d == NULL || d->table != DT_TAB_MBR)
		return 0;
	for (i = 0; i < d->nouter; i++)
		if ((d->outer[i].extended && d->outer[i].index < MBR_NPART &&
		    d->outer[i].start == s) || (dt_logical(d, i) &&
		    d->outer[i].ebr == s))
			return 1;
	return 0;
}

static const struct dt_outer *
logical_at(const struct dt_disk *d, uint64_t ebr)
{
	int i;

	for (i = 0; d != NULL && i < d->nouter; i++)
		if (dt_logical(d, i) && d->outer[i].ebr == ebr)
			return &d->outer[i];
	return NULL;
}

/* An entry with LBA only in its CHS fields; the old CHS when the same. */
static void
put_entry(uint8_t *p, const uint8_t *old, int active, uint8_t type,
    uint32_t start, uint32_t size)
{
	uint8_t e[16];

	memset(e, 0, sizeof(e));
	e[0] = active ? 0x80 : 0;
	e[1] = 0xfe; e[2] = 0xff; e[3] = 0xff;
	e[4] = type;
	e[5] = 0xfe; e[6] = 0xff; e[7] = 0xff;
	put32(e + 8, start);
	put32(e + 12, size);
	if (old != NULL && old[4] == type && memcmp(old + 8, e + 8, 8) == 0) {
		memcpy(e + 1, old + 1, 3);
		memcpy(e + 5, old + 5, 3);
	}
	memcpy(p, e, 16);
}

/*
 * EBR number k of the chain of d (0 is the first), in buf, and its sector
 * in *sect. With no logical entries, EBR 0 is an empty one at the start
 * of the extended entry. now is the disk as it is and old the sector as
 * it is: an EBR of the chain now keeps its other bytes, and an entry that
 * did not change keeps its CHS fields. Returns -1 when there is no EBR k.
 */
int
dt_ebr_build(const struct dt_disk *d, int k, const struct dt_disk *now,
    const uint8_t *old, uint8_t *buf, uint64_t *sect)
{
	const struct dt_outer *e, *o, *nx, *was;
	const uint8_t *oe;
	int idx[DT_MAXOUTER], n, x;

	if ((x = dt_ext_slot(d)) == -1)
		return -1;
	e = &d->outer[x];
	n = dt_logical_order(d, idx, DT_MAXOUTER);
	if (k < 0 || (n == 0 && k > 0) || (n > 0 && k >= n))
		return -1;
	*sect = n == 0 ? e->start : d->outer[idx[k]].ebr;
	if (old != NULL && dt_ebr_in(now, *sect) && dt_mbr_valid(old))
		memcpy(buf, old, d->secsize);
	else
		memset(buf, 0, d->secsize);
	oe = buf[510] == 0x55 && buf[511] == 0xaa ? old : NULL;
	memset(buf + MBR_PARTOFF, 0, 64);
	if (n > 0) {
		o = &d->outer[idx[k]];
		put_entry(buf + MBR_PARTOFF, oe != NULL ? oe + MBR_PARTOFF :
		    NULL, o->active, o->mbrtype, (uint32_t)(o->start - o->ebr),
		    (uint32_t)o->size);
		if (k + 1 < n) {
			nx = &d->outer[idx[k + 1]];
			put_entry(buf + MBR_PARTOFF + 16, oe != NULL ? oe +
			    MBR_PARTOFF + 16 : NULL, 0, 0x05,
			    (uint32_t)(nx->ebr - e->start),
			    (uint32_t)(nx->start + nx->size - nx->ebr));
			/* A link to an EBR whose entry did not change stays. */
			was = logical_at(now, nx->ebr);
			if (oe != NULL && is_extended(oe[MBR_PARTOFF + 20]) &&
			    dt_le32(oe + MBR_PARTOFF + 24) == nx->ebr -
			    e->start && was != NULL && was->start ==
			    nx->start && was->size == nx->size)
				memcpy(buf + MBR_PARTOFF + 16, oe + MBR_PARTOFF +
				    16, 16);
		}
	}
	buf[510] = 0x55;
	buf[511] = 0xaa;
	return 0;
}
