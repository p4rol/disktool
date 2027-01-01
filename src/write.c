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
 * write.c: the sectors of the MBR, the GPT and the disklabel, built from
 * the model, with no I/O. What the model does not hold is kept from the
 * sectors as read: the MBR boot code, and the fields of the label that
 * disktool does not change. The read side (mbr.c, gpt.c, label.c) reads
 * these sectors back, and the tests check that it finds the same model.
 */
#include <sys/types.h>
#include <sys/disklabel.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "disktool.h"

#define MBR_PARTOFF	446
#define GPT_ATTR_LEGACYBOOT	(1ULL << 2)

static void
put16(uint8_t *p, uint16_t v)
{
	p[0] = v & 0xff;
	p[1] = v >> 8;
}

static void
put32(uint8_t *p, uint32_t v)
{
	put16(p, v & 0xffff);
	put16(p + 2, v >> 16);
}

static void
put64(uint8_t *p, uint64_t v)
{
	put32(p, (uint32_t)v);
	put32(p + 4, (uint32_t)(v >> 32));
}

/* A GUID as dt_guid_text() writes it, back to its 16 bytes. */
static int
guid_bytes(const char *text, uint8_t *g)
{
	unsigned a, b, c, x[8];
	int i;

	if (strlen(text) != 36 || sscanf(text,
	    "%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x", &a, &b, &c, &x[0], &x[1],
	    &x[2], &x[3], &x[4], &x[5], &x[6], &x[7]) != 11)
		return -1;
	put32(g, a);
	put16(g + 4, (uint16_t)b);
	put16(g + 6, (uint16_t)c);
	for (i = 0; i < 8; i++)
		g[8 + i] = (uint8_t)x[i];
	return 0;
}

static void
random_guid(char *text, size_t size)
{
	uint8_t g[16];

	arc4random_buf(g, sizeof(g));
	g[7] = (g[7] & 0x0f) | 0x40;	/* version 4: random */
	g[8] = (g[8] & 0x3f) | 0x80;	/* the variant of RFC 4122 */
	dt_guid_text(g, text, size);
}

/*
 * Gives a new disk GUID, entry GUIDs and DUID where the model has none:
 * the queue leaves them empty, and Apply makes them just before it writes.
 */
void
dt_new_ids(struct dt_disk *d)
{
	uint8_t u[8];
	int i;

	if (d->table == DT_TAB_GPT) {
		if (d->diskguid[0] == '\0')
			random_guid(d->diskguid, sizeof(d->diskguid));
		for (i = 0; i < d->nouter; i++)
			if (d->outer[i].guid[0] == '\0')
				random_guid(d->outer[i].guid,
				    sizeof(d->outer[i].guid));
	}
	if (d->haslabel && d->duid[0] == '\0') {
		do
			arc4random_buf(u, sizeof(u));
		while (memcmp(u, "\0\0\0\0\0\0\0\0", 8) == 0);
		for (i = 0; i < 8; i++)
			snprintf(d->duid + 2 * i, 3, "%02x", u[i]);
	}
}

/*
 * Sector 0 for d. old is sector 0 as read (NULL: none): its boot code and
 * disk signature stay, and so does an entry that did not change, with its
 * CHS fields. A changed entry gets the CHS values that mean "use LBA".
 */
int
dt_mbr_build(const struct dt_disk *d, const uint8_t *old, uint8_t *s0,
    char *err, size_t esize)
{
	const struct dt_outer *o;
	uint8_t ent[16], *p;
	const uint8_t *q;
	uint64_t size;
	int i;

	if (old != NULL)
		memcpy(s0, old, d->secsize);
	else
		memset(s0, 0, d->secsize);
	if (old == NULL || dt_le16(old + 510) != 0xaa55)
		memset(s0, 0, MBR_PARTOFF);
	memset(s0 + MBR_PARTOFF, 0, 64);
	if (d->table == DT_TAB_GPT) {
		p = s0 + MBR_PARTOFF;
		p[1] = 0x00; p[2] = 0x02; p[3] = 0x00;
		p[4] = 0xee;
		p[5] = 0xfe; p[6] = 0xff; p[7] = 0xff;
		size = d->nsect - 1;
		put32(p + 8, 1);
		put32(p + 12, size > 0xffffffffULL ? 0xffffffffU :
		    (uint32_t)size);
	} else
		for (i = 0; i < d->nouter; i++) {
			o = &d->outer[i];
			if (o->index > 3)
				continue;
			if (o->start > 0xffffffffULL || o->size >
			    0xffffffffULL - o->start) {
				snprintf(err, esize, "MBR entry %d does not end "
				    "before sector 2^32", o->index);
				return -1;
			}
			memset(ent, 0, sizeof(ent));
			ent[0] = o->active ? 0x80 : 0;
			ent[1] = 0xfe; ent[2] = 0xff; ent[3] = 0xff;
			ent[4] = o->mbrtype;
			ent[5] = 0xfe; ent[6] = 0xff; ent[7] = 0xff;
			put32(ent + 8, (uint32_t)o->start);
			put32(ent + 12, (uint32_t)o->size);
			q = old != NULL ? old + MBR_PARTOFF + 16 * o->index :
			    NULL;
			if (q != NULL && memcmp(q + 4, ent + 4, 1) == 0 &&
			    memcmp(q + 8, ent + 8, 8) == 0) {
				memcpy(ent + 1, q + 1, 3);
				memcpy(ent + 5, q + 5, 3);
			}
			memcpy(s0 + MBR_PARTOFF + 16 * o->index, ent, 16);
		}
	put16(s0 + 510, 0xaa55);
	return 0;
}

/* A UTF-8 name as the UTF-16LE of a GPT entry (36 code units at most). */
static void
name_utf16(const char *s, uint8_t *out)
{
	const unsigned char *u = (const unsigned char *)s;
	unsigned c;
	int n = 0;

	while (*u != '\0' && n < 36) {
		if (*u < 0x80)
			c = *u++;
		else if ((*u & 0xe0) == 0xc0 && (u[1] & 0xc0) == 0x80) {
			c = (unsigned)(*u & 0x1f) << 6 | (u[1] & 0x3f);
			u += 2;
		} else if ((*u & 0xf0) == 0xe0 && (u[1] & 0xc0) == 0x80 &&
		    (u[2] & 0xc0) == 0x80) {
			c = (unsigned)(*u & 0x0f) << 12 |
			    (unsigned)(u[1] & 0x3f) << 6 | (u[2] & 0x3f);
			u += 3;
		} else {
			c = '?';
			u++;
		}
		put16(out + 2 * n++, (uint16_t)c);
	}
}

static void
gpt_header(const struct dt_disk *d, uint8_t *h, uint64_t self, uint64_t alt,
    uint64_t partlba, uint32_t entcrc)
{
	memset(h, 0, d->secsize);
	memcpy(h, "EFI PART", 8);
	put32(h + 8, 0x10000);
	put32(h + 12, 92);
	put64(h + 24, self);
	put64(h + 32, alt);
	put64(h + 40, d->gpt_first);
	put64(h + 48, d->gpt_last);
	guid_bytes(d->diskguid, h + 56);
	put64(h + 72, partlba);
	put32(h + 80, d->gpt_nent);
	put32(h + 84, d->gpt_entsize);
	put32(h + 88, entcrc);
	put32(h + 16, dt_crc32(h, 92));
}

/*
 * Both copies of the GPT for d. The ids must be set (dt_new_ids). The
 * entries keep the number and size the GPT had; entries of more than 128
 * bytes hold data that disktool does not know, so they are refused.
 */
int
dt_gpt_build(const struct dt_disk *d, struct dt_gptbuf *g, char *err,
    size_t esize)
{
	const struct dt_outer *o;
	size_t entlen;
	uint8_t *e;
	int i;

	memset(g, 0, sizeof(*g));
	if (d->gpt_entsize != DT_GPT_ENTSIZE) {
		snprintf(err, esize, "GPT entries of %u bytes: disktool writes "
		    "only entries of %d bytes", d->gpt_entsize,
		    DT_GPT_ENTSIZE);
		return -1;
	}
	if (d->gpt_nent == 0 || d->gpt_nent > 1024) {
		snprintf(err, esize, "a GPT of %u entries cannot be written",
		    d->gpt_nent);
		return -1;
	}
	entlen = (size_t)d->gpt_nent * d->gpt_entsize;
	g->entsect = dt_gpt_entsect(d);
	g->pentlba = d->gpt_partlba;
	g->balt = d->gpt_alt;
	g->bentlba = d->gpt_alt - g->entsect;
	if (g->pentlba < 2 || g->pentlba + g->entsect > d->gpt_first ||
	    d->gpt_alt >= d->nsect || g->bentlba <= d->gpt_last ||
	    d->gpt_first > d->gpt_last) {
		snprintf(err, esize, "%s", "the GPT does not fit: its entries "
		    "overlap the usable sectors");
		return -1;
	}
	if ((g->ents = calloc(g->entsect, d->secsize)) == NULL ||
	    (g->pri = malloc(d->secsize)) == NULL ||
	    (g->bak = malloc(d->secsize)) == NULL) {
		dt_gpt_free(g);
		snprintf(err, esize, "%s", "out of memory");
		return -1;
	}
	for (i = 0; i < d->nouter; i++) {
		o = &d->outer[i];
		if (o->index < 0 || (uint32_t)o->index >= d->gpt_nent ||
		    o->size == 0) {
			dt_gpt_free(g);
			snprintf(err, esize, "GPT entry %d cannot be written",
			    o->index);
			return -1;
		}
		e = g->ents + (size_t)o->index * d->gpt_entsize;
		if (guid_bytes(o->type, e) == -1 ||
		    guid_bytes(o->guid, e + 16) == -1) {
			dt_gpt_free(g);
			snprintf(err, esize, "GPT entry %d has no type or GUID",
			    o->index);
			return -1;
		}
		put64(e + 32, o->start);
		put64(e + 40, o->start + o->size - 1);
		put64(e + 48, (o->attrs & ~GPT_ATTR_LEGACYBOOT) |
		    (o->active ? GPT_ATTR_LEGACYBOOT : 0));
		name_utf16(o->name, e + 56);
	}
	gpt_header(d, g->pri, 1, g->balt, g->pentlba, dt_crc32(g->ents,
	    entlen));
	gpt_header(d, g->bak, g->balt, 1, g->bentlba, dt_crc32(g->ents,
	    entlen));
	return 0;
}

void
dt_gpt_free(struct dt_gptbuf *g)
{
	free(g->ents);
	free(g->pri);
	free(g->bak);
	memset(g, 0, sizeof(*g));
}

static uint16_t
label_sum(const struct disklabel *l)
{
	const uint8_t *p = (const uint8_t *)l;
	size_t i, len;
	uint16_t sum = 0;

	len = offsetof(struct disklabel, d_partitions) +
	    l->d_npartitions * sizeof(struct partition);
	for (i = 0; i + 1 < len; i += 2)
		sum ^= (uint16_t)(p[i] | p[i + 1] << 8);
	return sum;
}

/* A new label for an image, as the kernel makes one for a disk. */
void
dt_label_default(const struct dt_disk *d, struct disklabel *l)
{
	memset(l, 0, sizeof(*l));
	l->d_magic = l->d_magic2 = DISKMAGIC;
	l->d_type = DTYPE_SCSI;
	strncpy(l->d_typename, "SCSI disk", sizeof(l->d_typename));
	strncpy(l->d_packname, "fictitious", sizeof(l->d_packname));
	l->d_secsize = d->secsize;
	l->d_nsectors = 63;
	l->d_ntracks = 255;
	l->d_secpercyl = 63 * 255;
	l->d_ncylinders = (uint32_t)(d->nsect / l->d_secpercyl);
	DL_SETDSIZE(l, d->nsect);
	l->d_version = 1;
	l->d_npartitions = MAXPARTITIONS;
}

/* The label in a sector as read; -1 when there is none. */
int
dt_label_parse(const uint8_t *sect, uint32_t secsize, struct disklabel *l)
{
	size_t len = sizeof(*l);

	memset(l, 0, sizeof(*l));
	if (len > secsize - LABELOFFSET)
		len = secsize - LABELOFFSET;
	memcpy(l, sect + LABELOFFSET, len);
	if (l->d_magic != DISKMAGIC || l->d_magic2 != DISKMAGIC ||
	    l->d_npartitions == 0 || l->d_npartitions > MAXPARTITIONS)
		return -1;
	return 0;
}

/*
 * The partitions, area and DUID of the model, put in l; the rest of l
 * stays as it was.
 */
void
dt_label_fill(const struct dt_disk *d, struct disklabel *l)
{
	const struct dt_part *p;
	struct partition *lp;
	unsigned v;
	int k;

	for (k = 0; k < 8; k++)
		if (sscanf(d->duid + 2 * k, "%2x", &v) == 1)
			l->d_uid[k] = (u_char)v;
	DL_SETBSTART(l, d->bstart);
	DL_SETBEND(l, d->bend);
	l->d_npartitions = MAXPARTITIONS;
	for (k = 0; k < MAXPARTITIONS; k++) {
		lp = &l->d_partitions[k];
		p = k < d->npart ? &d->part[k] : NULL;
		memset(lp, 0, sizeof(*lp));
		if (p == NULL || p->letter == 0)
			continue;
		DL_SETPOFFSET(lp, p->off);
		DL_SETPSIZE(lp, p->size);
		lp->p_fstype = p->fstype;
		lp->p_fragblock = p->fragblock;
		lp->p_cpg = p->cpg;
	}
	dt_label_checksum(l);
}

void
dt_label_checksum(struct disklabel *l)
{
	l->d_checksum = 0;
	l->d_checksum = label_sum(l);
}

/* l in the label sector sect (as read: the rest of the sector stays). */
void
dt_label_sector(const struct disklabel *l, uint8_t *sect, uint32_t secsize)
{
	size_t len = offsetof(struct disklabel, d_partitions) +
	    MAXPARTITIONS * sizeof(struct partition);

	if (len > secsize - LABELOFFSET)
		len = secsize - LABELOFFSET;
	memcpy(sect + LABELOFFSET, l, len);
}

/* l as disklabel(8) prints it, which "disklabel -R" reads back. */
void
dt_label_text(const struct disklabel *l, const char *dev, char *buf,
    size_t size)
{
	const struct partition *p;
	size_t n = 0;
	int k;

#define ADD(...) do {							\
	if (n < size)							\
		n += snprintf(buf + n, size - n, __VA_ARGS__);		\
} while (0)
	ADD("# %s:\n", dev);
	if (dt_dktype_name(l->d_type) != NULL)
		ADD("type: %s\n", dt_dktype_name(l->d_type));
	else
		ADD("type: %u\n", l->d_type);
	ADD("disk: %.*s\n", (int)sizeof(l->d_typename), l->d_typename);
	ADD("label: %.*s\n", (int)sizeof(l->d_packname), l->d_packname);
	ADD("duid: %02x%02x%02x%02x%02x%02x%02x%02x\n", l->d_uid[0],
	    l->d_uid[1], l->d_uid[2], l->d_uid[3], l->d_uid[4], l->d_uid[5],
	    l->d_uid[6], l->d_uid[7]);
	ADD("flags:%s\n", l->d_flags & D_VENDOR ? " vendor" : "");
	ADD("bytes/sector: %u\n", l->d_secsize);
	ADD("sectors/track: %u\n", l->d_nsectors);
	ADD("tracks/cylinder: %u\n", l->d_ntracks);
	ADD("sectors/cylinder: %u\n", l->d_secpercyl);
	ADD("cylinders: %u\n", l->d_ncylinders);
	ADD("total sectors: %llu\n", (unsigned long long)DL_GETDSIZE(l));
	ADD("boundstart: %llu\n", (unsigned long long)DL_GETBSTART(l));
	ADD("boundend: %llu\n", (unsigned long long)DL_GETBEND(l));
	ADD("\n%u partitions:\n", l->d_npartitions);
	ADD("#                size           offset  fstype [fsize bsize   "
	    "cpg]\n");
	for (k = 0; k < l->d_npartitions && k < MAXPARTITIONS; k++) {
		p = &l->d_partitions[k];
		if (DL_GETPSIZE(p) == 0)
			continue;
		ADD("  %c: %16llu %16llu ", 'a' + k,
		    (unsigned long long)DL_GETPSIZE(p),
		    (unsigned long long)DL_GETPOFFSET(p));
		if (strcmp(dt_fstype_name(p->p_fstype), "unknown") == 0)
			ADD("%7u", p->p_fstype);
		else
			ADD("%7.7s", dt_fstype_name(p->p_fstype));
		if (p->p_fstype == FS_BSDFFS)
			ADD("  %5u %5u %5u", DISKLABELV1_FFS_FSIZE(
			    p->p_fragblock), DISKLABELV1_FFS_BSIZE(
			    p->p_fragblock), p->p_cpg);
		ADD("\n");
	}
#undef ADD
}

static const struct dt_outer *
outer_at(const struct dt_disk *d, int index)
{
	int i;

	for (i = 0; i < d->nouter; i++)
		if (d->outer[i].index == index)
			return &d->outer[i];
	return NULL;
}

/*
 * Do want and got have the same tables? want is what the queue expects and
 * got what was read; an id that want does not have yet (a new GUID or
 * DUID) is not compared. Filesystems are not compared: a format changes
 * them. dt_outer_equal compares the MBR or GPT, dt_label_equal the label.
 */
/* The sectors of one copy of the GPT entries. */
uint64_t
dt_gpt_entsect(const struct dt_disk *d)
{
	return ((uint64_t)d->gpt_nent * d->gpt_entsize + d->secsize - 1) /
	    d->secsize;
}

int
dt_outer_equal(const struct dt_disk *want, const struct dt_disk *got,
    char *why, size_t size)
{
	static const char *const tab[] = { "no table", "an MBR", "a GPT" };
	const struct dt_outer *a, *b;
	const char *w = want->table == DT_TAB_GPT ? "GPT" : "MBR";
	int i;

	if (want->nsect != got->nsect || want->secsize != got->secsize) {
		snprintf(why, size, "the disk has %llu sectors of %u bytes, "
		    "not %llu of %u", (unsigned long long)got->nsect,
		    got->secsize, (unsigned long long)want->nsect,
		    want->secsize);
		return 0;
	}
	if (want->table != got->table) {
		snprintf(why, size, "the disk has %s, not %s", tab[got->table],
		    tab[want->table]);
		return 0;
	}
	if (want->table == DT_TAB_GPT) {
		if (want->gpt_first != got->gpt_first ||
		    want->gpt_last != got->gpt_last ||
		    want->gpt_alt != got->gpt_alt) {
			snprintf(why, size, "%s", "the GPT header changed");
			return 0;
		}
		if (want->diskguid[0] != '\0' &&
		    strcasecmp(want->diskguid, got->diskguid) != 0) {
			snprintf(why, size, "%s", "the disk GUID changed");
			return 0;
		}
	}
	for (i = 0; i < want->nouter + got->nouter; i++) {
		a = i < want->nouter ? &want->outer[i] : NULL;
		b = i < want->nouter ? outer_at(got, a->index) : NULL;
		if (i >= want->nouter) {
			b = &got->outer[i - want->nouter];
			if (outer_at(want, b->index) != NULL)
				continue;
			snprintf(why, size, "%s entry %d is new", w, b->index);
			return 0;
		}
		if (b == NULL) {
			snprintf(why, size, "%s entry %d is gone", w, a->index);
			return 0;
		}
		if (a->start != b->start || a->size != b->size ||
		    a->active != b->active || (want->table == DT_TAB_MBR &&
		    a->mbrtype != b->mbrtype) || (want->table == DT_TAB_GPT &&
		    (strcasecmp(a->type, b->type) != 0 ||
		    strcmp(a->name, b->name) != 0 || a->attrs != b->attrs ||
		    (a->guid[0] != '\0' && strcasecmp(a->guid, b->guid) !=
		    0)))) {
			snprintf(why, size, "%s entry %d changed", w, a->index);
			return 0;
		}
		if (want->table == DT_TAB_MBR && a->index >= 4 &&
		    a->ebr != b->ebr) {
			snprintf(why, size, "the extended boot record of logical "
			    "entry %d is in sector %llu, not %llu", a->index,
			    (unsigned long long)b->ebr,
			    (unsigned long long)a->ebr);
			return 0;
		}
	}
	return 1;
}

int
dt_label_equal(const struct dt_disk *want, const struct dt_disk *got,
    char *why, size_t size)
{
	const struct dt_part *p, *q;
	int k;

	if (want->haslabel != got->haslabel) {
		snprintf(why, size, "%s", want->haslabel ? "the disklabel is "
		    "gone" : "the disk has a disklabel");
		return 0;
	}
	if (!want->haslabel)
		return 1;
	if ((want->duid[0] != '\0' && strcmp(want->duid, got->duid) != 0) ||
	    want->labelsect != got->labelsect || want->bstart != got->bstart ||
	    want->bend != got->bend) {
		snprintf(why, size, "%s", "the disklabel header changed (place, "
		    "DUID or OpenBSD area)");
		return 0;
	}
	for (k = 0; k < DT_MAXPART; k++) {
		p = k < want->npart ? &want->part[k] : NULL;
		q = k < got->npart ? &got->part[k] : NULL;
		if (p != NULL && p->letter == 0)
			p = NULL;
		if (q != NULL && q->letter == 0)
			q = NULL;
		if (p == NULL && q == NULL)
			continue;
		if (p == NULL || q == NULL || p->off != q->off ||
		    p->size != q->size || p->fstype != q->fstype) {
			snprintf(why, size, "partition %c %s", 'a' + k,
			    p == NULL ? "is new" : q == NULL ? "is gone" :
			    "changed");
			return 0;
		}
	}
	return 1;
}

int
dt_tables_equal(const struct dt_disk *want, const struct dt_disk *got,
    char *why, size_t size)
{
	return dt_outer_equal(want, got, why, size) &&
	    dt_label_equal(want, got, why, size);
}
