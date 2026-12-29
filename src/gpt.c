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
 * gpt.c: the GPT. Both headers and both copies of the entries are read and
 * checked against their CRC32; the primary copy is used when it is good.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disktool.h"

/* Offsets in the GPT header and in one entry (UEFI 2.x, little-endian). */
#define GH_SIG		0
#define GH_REV		8
#define GH_SIZE		12
#define GH_CSUM		16
#define GH_SELF		24
#define GH_ALT		32
#define GH_FIRST	40
#define GH_LAST		48
#define GH_GUID		56
#define GH_PARTLBA	72
#define GH_PARTNUM	80
#define GH_PARTSIZE	84
#define GH_PARTCSUM	88
#define GH_MINSIZE	92

#define GE_TYPE		0
#define GE_GUID		16
#define GE_START	32
#define GE_END		40
#define GE_ATTRS	48
#define GE_NAME		56
#define GE_NAMELEN	36	/* UTF-16 code units */
#define GE_MINSIZE	128

#define GPT_MAXENTRIES	1024
#define GPT_ATTR_LEGACYBOOT	(1ULL << 2)

struct gpt_copy {
	uint8_t		*hdr;		/* one sector */
	uint8_t		*ents;
	size_t		 entlen;
	char		 why[96];	/* empty when the copy is good */
};

static void
copy_free(struct gpt_copy *c)
{
	free(c->hdr);
	free(c->ents);
	memset(c, 0, sizeof(*c));
}

static int
read_copy(const struct dt_src *src, uint64_t lba, struct gpt_copy *c)
{
	uint32_t hsize, num, esize, crc;
	uint64_t partlba, nsect;
	uint8_t *tmp;

	memset(c, 0, sizeof(*c));
	if ((c->hdr = malloc(src->secsize)) == NULL) {
		snprintf(c->why, sizeof(c->why), "out of memory");
		return -1;
	}
	if (dt_read(src, lba, 1, c->hdr) == -1) {
		snprintf(c->why, sizeof(c->why), "sector %llu cannot be read",
		    (unsigned long long)lba);
		return -1;
	}
	if (memcmp(c->hdr + GH_SIG, "EFI PART", 8) != 0) {
		snprintf(c->why, sizeof(c->why), "no header at sector %llu",
		    (unsigned long long)lba);
		return -1;
	}
	hsize = dt_le32(c->hdr + GH_SIZE);
	if (hsize < GH_MINSIZE || hsize > src->secsize) {
		snprintf(c->why, sizeof(c->why), "header size %u is wrong",
		    hsize);
		return -1;
	}
	if ((tmp = malloc(hsize)) == NULL) {
		snprintf(c->why, sizeof(c->why), "out of memory");
		return -1;
	}
	memcpy(tmp, c->hdr, hsize);
	memset(tmp + GH_CSUM, 0, 4);
	crc = dt_crc32(tmp, hsize);
	free(tmp);
	if (crc != dt_le32(c->hdr + GH_CSUM)) {
		snprintf(c->why, sizeof(c->why), "header CRC is wrong at sector "
		    "%llu", (unsigned long long)lba);
		return -1;
	}
	if (dt_le64(c->hdr + GH_SELF) != lba) {
		snprintf(c->why, sizeof(c->why), "header at sector %llu names "
		    "sector %llu as its own", (unsigned long long)lba,
		    (unsigned long long)dt_le64(c->hdr + GH_SELF));
		return -1;
	}
	num = dt_le32(c->hdr + GH_PARTNUM);
	esize = dt_le32(c->hdr + GH_PARTSIZE);
	partlba = dt_le64(c->hdr + GH_PARTLBA);
	if (esize < GE_MINSIZE || esize % 8 != 0 || num > GPT_MAXENTRIES) {
		snprintf(c->why, sizeof(c->why), "%u entries of %u bytes is "
		    "not a GPT", num, esize);
		return -1;
	}
	c->entlen = (size_t)num * esize;
	nsect = (c->entlen + src->secsize - 1) / src->secsize;
	if (nsect == 0)
		nsect = 1;
	if ((c->ents = calloc(nsect, src->secsize)) == NULL) {
		snprintf(c->why, sizeof(c->why), "out of memory");
		return -1;
	}
	if (dt_read(src, partlba, nsect, c->ents) == -1) {
		snprintf(c->why, sizeof(c->why), "entries at sector %llu cannot "
		    "be read", (unsigned long long)partlba);
		return -1;
	}
	if (dt_crc32(c->ents, c->entlen) != dt_le32(c->hdr + GH_PARTCSUM)) {
		snprintf(c->why, sizeof(c->why), "entries CRC is wrong at sector "
		    "%llu", (unsigned long long)partlba);
		return -1;
	}
	return 0;
}

/* A GPT name (UTF-16LE) as UTF-8; control characters become '?'. */
static void
name_utf8(const uint8_t *p, char *out, size_t len)
{
	size_t o = 0;
	unsigned c;
	int i;

	for (i = 0; i < GE_NAMELEN; i++) {
		c = dt_le16(p + 2 * i);
		if (c == 0)
			break;
		if (c < 0x20 || c == 0x7f || (c >= 0xd800 && c <= 0xdfff))
			c = '?';
		if (c < 0x80 && o + 1 < len)
			out[o++] = (char)c;
		else if (c < 0x800 && o + 2 < len) {
			out[o++] = (char)(0xc0 | c >> 6);
			out[o++] = (char)(0x80 | (c & 0x3f));
		} else if (c >= 0x800 && o + 3 < len) {
			out[o++] = (char)(0xe0 | c >> 12);
			out[o++] = (char)(0x80 | ((c >> 6) & 0x3f));
			out[o++] = (char)(0x80 | (c & 0x3f));
		}
	}
	out[o] = '\0';
}

static int
all_zero(const uint8_t *p, size_t n)
{
	while (n-- > 0)
		if (*p++ != 0)
			return 0;
	return 1;
}

int
dt_gpt_read(const struct dt_src *src, struct dt_disk *d)
{
	struct gpt_copy pri, bak, *use;
	uint64_t alt, start, end;
	uint32_t num, esize, i;
	struct dt_outer *o;
	const uint8_t *e;

	read_copy(src, 1, &pri);
	alt = src->nsect - 1;
	if (pri.why[0] == '\0')
		alt = dt_le64(pri.hdr + GH_ALT);
	read_copy(src, alt, &bak);
	if (pri.why[0] != '\0' && bak.why[0] != '\0') {
		dt_warn(d, "no good GPT: %s; backup: %s", pri.why, bak.why);
		copy_free(&pri);
		copy_free(&bak);
		return -1;
	}
	if (pri.why[0] != '\0')
		dt_warn(d, "the primary GPT is damaged (%s); the backup is shown",
		    pri.why);
	else if (bak.why[0] != '\0')
		dt_warn(d, "the backup GPT is damaged or missing (%s)", bak.why);
	else if (pri.entlen != bak.entlen ||
	    memcmp(pri.ents, bak.ents, pri.entlen) != 0)
		dt_warn(d, "the primary and backup GPT entries differ");
	if (pri.why[0] == '\0' && alt != src->nsect - 1)
		dt_warn(d, "the backup GPT header is at sector %llu, not at the "
		    "last sector %llu: the disk may have grown",
		    (unsigned long long)alt,
		    (unsigned long long)(src->nsect - 1));

	use = pri.why[0] == '\0' ? &pri : &bak;
	d->table = DT_TAB_GPT;
	d->gpt_alt = alt;
	d->gpt_first = dt_le64(use->hdr + GH_FIRST);
	d->gpt_last = dt_le64(use->hdr + GH_LAST);
	dt_guid_text(use->hdr + GH_GUID, d->diskguid, sizeof(d->diskguid));
	if (d->gpt_last >= src->nsect || d->gpt_first > d->gpt_last)
		dt_warn(d, "the GPT's usable area %llu to %llu does not fit the "
		    "disk", (unsigned long long)d->gpt_first,
		    (unsigned long long)d->gpt_last);

	num = dt_le32(use->hdr + GH_PARTNUM);
	esize = dt_le32(use->hdr + GH_PARTSIZE);
	d->gpt_nent = num;
	d->gpt_entsize = esize;
	/* The primary entries: where the primary header says, or LBA 2. */
	d->gpt_partlba = use == &pri ? dt_le64(pri.hdr + GH_PARTLBA) : 2;
	for (i = 0; i < num; i++) {
		e = use->ents + (size_t)i * esize;
		if (all_zero(e + GE_TYPE, 16))
			continue;
		start = dt_le64(e + GE_START);
		end = dt_le64(e + GE_END);
		if (end < start) {
			dt_warn(d, "GPT entry %u ends before it starts", i);
			continue;
		}
		if (d->nouter >= DT_MAXOUTER) {
			dt_warn(d, "more than %d GPT entries; the rest are not "
			    "shown", DT_MAXOUTER);
			break;
		}
		o = &d->outer[d->nouter++];
		memset(o, 0, sizeof(*o));
		o->index = (int)i;
		dt_guid_text(e + GE_TYPE, o->type, sizeof(o->type));
		dt_guid_text(e + GE_GUID, o->guid, sizeof(o->guid));
		name_utf8(e + GE_NAME, o->name, sizeof(o->name));
		o->start = start;
		o->size = end - start + 1;
		o->attrs = dt_le64(e + GE_ATTRS);
		o->active = (o->attrs & GPT_ATTR_LEGACYBOOT) != 0;
	}
	copy_free(&pri);
	copy_free(&bak);
	return 0;
}
