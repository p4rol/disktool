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
		if (e0[4] != 0 && dt_le32(e0 + 12) != 0)
			add_entry(d, (*next_index)++, e0[4],
			    ebr + dt_le32(e0 + 8), dt_le32(e0 + 12),
			    e0[0] == 0x80);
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
		if (o != NULL && o->extended && o->size > 0)
			walk_ebr(src, d, o->start, &next_index);
	}
	return 0;
}
