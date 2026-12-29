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
 * label.c: the disklabel, read from the disk itself. It is in sector 1 of
 * the OpenBSD partition (spike S0), or in sector 1 of the disk when there
 * is no OpenBSD partition. A label with a wrong checksum is not used, as
 * the kernel does not use it.
 */
#include <sys/types.h>
#include <sys/disklabel.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disktool.h"

static void
copy_name(char *dst, const char *src, size_t srclen)
{
	size_t n = 0;

	while (n < srclen && src[n] != '\0')
		n++;
	while (n > 0 && src[n - 1] == ' ')
		n--;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

int
dt_label_read(const struct dt_src *src, struct dt_disk *d)
{
	const size_t hdr = offsetof(struct disklabel, d_partitions);
	struct disklabel dl;
	struct partition *p;
	struct dt_part *dp;
	uint64_t base = 0;
	uint16_t sum;
	uint8_t *buf;
	size_t len, i;
	int k, nonzero;

	if (d->obsd >= 0)
		base = d->outer[d->obsd].start;
	d->labelsect = base + DOS_LABELSECTOR;
	if ((buf = malloc(src->secsize)) == NULL)
		return -1;
	if (dt_read(src, d->labelsect, 1, buf) == -1) {
		dt_warn(d, "the disklabel sector %llu cannot be read",
		    (unsigned long long)d->labelsect);
		free(buf);
		return -1;
	}
	memset(&dl, 0, sizeof(dl));
	len = hdr + DT_MAXPART * sizeof(struct partition);
	if (len > src->secsize - LABELOFFSET)
		len = src->secsize - LABELOFFSET;
	memcpy(&dl, buf + LABELOFFSET, len);
	if (dl.d_magic != DISKMAGIC || dl.d_magic2 != DISKMAGIC) {
		free(buf);
		return 0;
	}
	if (dl.d_npartitions == 0 || dl.d_npartitions > DT_MAXPART) {
		dt_warn(d, "the disklabel in sector %llu claims %u partitions; "
		    "it is not used", (unsigned long long)d->labelsect,
		    dl.d_npartitions);
		free(buf);
		return 0;
	}
	sum = 0;
	for (i = 0; i < hdr + dl.d_npartitions * sizeof(struct partition);
	    i += 2)
		sum ^= dt_le16(buf + LABELOFFSET + i);
	free(buf);
	if (sum != 0) {
		dt_warn(d, "the disklabel in sector %llu has a wrong checksum; "
		    "it is not used", (unsigned long long)d->labelsect);
		return 0;
	}

	d->haslabel = 1;
	nonzero = 0;
	for (k = 0; k < 8; k++)
		nonzero |= dl.d_uid[k];
	if (nonzero)
		for (k = 0; k < 8; k++)
			snprintf(d->duid + 2 * k, 3, "%02x", dl.d_uid[k]);
	copy_name(d->typename, dl.d_typename, sizeof(dl.d_typename));
	copy_name(d->packname, dl.d_packname, sizeof(dl.d_packname));
	d->bstart = DL_GETBSTART(&dl);
	d->bend = DL_GETBEND(&dl);
	d->npart = dl.d_npartitions;
	if (dl.d_secsize != src->secsize)
		dt_warn(d, "the disklabel says %u-byte sectors; the disk has "
		    "%u-byte sectors", dl.d_secsize, src->secsize);
	for (k = 0; k < dl.d_npartitions; k++) {
		p = &dl.d_partitions[k];
		dp = &d->part[k];
		memset(dp, 0, sizeof(*dp));
		dp->outer = -1;
		dp->size = DL_GETPSIZE(p);
		if (dp->size == 0 && k != RAW_PART)
			continue;
		dp->letter = 'a' + k;
		dp->off = DL_GETPOFFSET(p);
		dp->fstype = p->p_fstype;
		dp->fragblock = p->p_fragblock;
		dp->cpg = p->p_cpg;
	}
	return 0;
}
