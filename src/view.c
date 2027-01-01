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
 * view.c: what "show" and the screen print about a disk, with no I/O: the
 * notes of each entry, the rows of the table in disk order, the segments
 * of the bar, and the lines of the info dialogue.
 */
#include <sys/types.h>
#include <sys/disklabel.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disktool.h"

static void note(char *, size_t, const char *, ...)
    __attribute__((__format__(__printf__, 3, 4)));

/* Adds one note to buf, after a "; " when buf has notes already. */
static void
note(char *buf, size_t size, const char *fmt, ...)
{
	size_t len = strlen(buf);
	va_list ap;

	if (len > 0 && len + 2 < size) {
		memcpy(buf + len, "; ", 3);
		len += 2;
	}
	if (len >= size)
		return;
	va_start(ap, fmt);
	vsnprintf(buf + len, size - len, fmt, ap);
	va_end(ap);
}

/* What the queue does, as a note: "new", "new ffs2", "format ffs2" ... */
static void
plan_note(char *buf, size_t size, int plan, int planfs)
{
	if (plan & DT_PLAN_RECOVER)
		note(buf, size, "%s", "queued: recovered, with no format");
	else if ((plan & DT_PLAN_NEW) && (plan & DT_PLAN_FORMAT))
		note(buf, size, "queued: new, with %s", dt_fs_name(planfs));
	else if (plan & DT_PLAN_COPY)
		note(buf, size, "%s", "queued: new, a copy with the data");
	else if (plan & DT_PLAN_NEW)
		note(buf, size, "%s", "queued: new");
	else if (plan & DT_PLAN_FORMAT)
		note(buf, size, "queued: new %s filesystem", dt_fs_name(planfs));
	if (plan & DT_PLAN_REPAIR)
		note(buf, size, "%s", "queued: check and repair");
	else if (plan & DT_PLAN_CHECK)
		note(buf, size, "%s", "queued: check");
	if (plan & DT_PLAN_RELABEL)
		note(buf, size, "%s", "queued: new label");
	if (plan & DT_PLAN_UUID)
		note(buf, size, "%s", "queued: new UUID");
	if (plan & DT_PLAN_RESIZE)
		note(buf, size, "%s", "queued: new size");
	if (plan & DT_PLAN_MOVE)
		note(buf, size, "%s", "queued: new start");
	if (plan & DT_PLAN_CHANGED)
		note(buf, size, "%s", "queued: changed");
	if (plan & DT_PLAN_SOFTRAID)
		note(buf, size, "%s", "queued: a chunk of a new softraid volume");
	if (plan & DT_PLAN_ATTACH)
		note(buf, size, "%s", "queued: attach its softraid volume");
	if (plan & DT_PLAN_DETACH)
		note(buf, size, "%s", "queued: detach its softraid volume");
}

static const char *
what(const struct dt_disk *d)
{
	return d->table == DT_TAB_GPT ? "GPT" : "MBR";
}

/*
 * The table of the disk, for the notes of the disk row: "MBR", "new GPT",
 * "GPT, no entries" or "no table"; short: "GPT, empty", for the narrow
 * Notes column. The Type column of the disk row stays blank: Type is the
 * type of a partition, and the disk row is none.
 */
static void
disk_table(const struct dt_disk *d, int brief, char *buf, size_t size)
{
	if (d->table == DT_TAB_NONE)
		snprintf(buf, size, "%s", "no table");
	else
		snprintf(buf, size, "%s%s%s", d->newtable ? "new " : "",
		    what(d), d->nouter != 0 ? "" : brief ? ", empty" :
		    ", no entries");
}

void
dt_outer_type(const struct dt_disk *d, int i, char *buf, size_t size)
{
	const struct dt_outer *o = &d->outer[i];
	const char *name;

	if (d->table == DT_TAB_GPT) {
		name = dt_gpt_name(o->type);
		snprintf(buf, size, "%s", name != NULL ? name : "unknown type");
	} else
		snprintf(buf, size, "%02X %s", o->mbrtype,
		    dt_mbr_name(o->mbrtype));
}

void
dt_outer_notes(const struct dt_disk *d, int i, char *buf, size_t size)
{
	const struct dt_outer *o = &d->outer[i];
	const struct dt_fs *fs = &d->outerfs[i];

	buf[0] = '\0';
	plan_note(buf, size, o->plan, o->planfs);
	if (d->table == DT_TAB_GPT && o->name[0] != '\0')
		note(buf, size, "name \"%s\"", o->name);
	if (o->openbsd)
		note(buf, size, "%s", d->haslabel ? "holds the disklabel" :
		    d->labelback ? "its disklabel shows after Apply" :
		    "no disklabel");
	if (o->letter != 0)
		note(buf, size, "letter %c in the disklabel", o->letter);
	if (o->index >= 4 && d->table == DT_TAB_MBR)
		note(buf, size, "%s", "logical");
	if (fs->label[0] != '\0')
		note(buf, size, "label \"%s\"", fs->label);
	if (fs->problem[0] != '\0')
		note(buf, size, "%s", fs->problem);
}

/*
 * A partition with fstype RAID: what its softraid metadata says, and, on
 * a disk, whether the chunk is attached (bio). Chunks count from 1.
 */
static void
sr_notes(const struct dt_disk *d, const struct dt_part *p, char *buf,
    size_t size)
{
	const struct dt_srmeta *m = &p->sr;
	char st[32] = "";

	if (p->srdev[0] != '\0' && p->srstatus != 0)
		snprintf(st, sizeof(st), ", %s",
		    dt_bio_cstatus(p->srstatus));
	if (p->srdev[0] != '\0' && m->valid)
		note(buf, size, "in use: softraid %s %s, chunk %u of %u%s",
		    dt_sr_level(m->level), p->srdev, m->chunkid + 1,
		    m->nchunk, st);
	else if (p->srdev[0] != '\0')
		note(buf, size, "in use: softraid chunk of %s%s", p->srdev,
		    st);
	else if (p->use & DT_USE_RAID) {
		note(buf, size, "%s", "in use: softraid chunk");
		if (m->valid)
			note(buf, size, "softraid %s, chunk %u of %u",
			    dt_sr_level(m->level), m->chunkid + 1, m->nchunk);
	} else if (m->valid)
		note(buf, size, "softraid %s, chunk %u of %u%s",
		    dt_sr_level(m->level), m->chunkid + 1, m->nchunk,
		    d->image ? "" : ", not attached");
	else if (p->fstype == FS_RAID && !(p->plan & DT_PLAN_NEW))
		note(buf, size, "%s", "no softraid metadata");
	if (m->valid && m->problem[0] != '\0')
		note(buf, size, "%s", m->problem);
}

/* A disk that is a softraid volume: "softraid RAID 1 volume, online:
 * chunks sd1a, sd2a". Empty when it is not one. */
void
dt_vol_line(const struct dt_disk *d, char *buf, size_t size)
{
	const struct dt_biovol *v = &d->vol;
	size_t len;
	int k;

	buf[0] = '\0';
	if (!d->isvol)
		return;
	snprintf(buf, size, "softraid %s volume, %s: chunk%s",
	    dt_sr_level((uint32_t)v->level), dt_bio_vstatus(v->status),
	    v->nchunk == 1 ? "" : "s");
	for (k = 0; k < v->nchunk; k++) {
		len = strlen(buf);
		if (len >= size)
			break;
		snprintf(buf + len, size - len, "%s %s%s%s%s", k > 0 ? "," : "",
		    v->chunk[k], v->cstatus[k] != 0 ? " (" : "",
		    v->cstatus[k] != 0 ? dt_bio_cstatus(v->cstatus[k]) : "",
		    v->cstatus[k] != 0 ? ")" : "");
	}
}

/* The softraid metadata of p, for the info box and show -v. */
void
dt_sr_line(const struct dt_part *p, char *buf, size_t size)
{
	const struct dt_srmeta *m = &p->sr;

	buf[0] = '\0';
	if (!m->valid)
		return;
	snprintf(buf, size, "softraid uuid %s, volume of %llu sectors from "
	    "sector %u, last attached as %s", m->uuid,
	    (unsigned long long)m->vsize, m->datablk,
	    m->vdev[0] != '\0' ? m->vdev : "?");
}

/*
 * What a partition on data in use overlaps, named as you know it: the
 * mount point, the swap or the softraid volume. Brief, for the Notes
 * column: "overlaps /cache", or "overlaps c" when that does not fit in
 * size. Else the full note, with what a write does.
 */
static void
busy_note(const struct dt_disk *d, const struct dt_part *p, int brief,
    char *buf, size_t size)
{
	const struct dt_part *q = &d->part[p->busy - 'a'];
	const char *harm = "writing here would destroy its data";
	int len = -1;

	if (brief) {
		if ((q->use & DT_USE_MOUNTED) && q->mount[0] != '\0')
			len = snprintf(buf, size, "overlaps %s", q->mount);
		else if (q->use & DT_USE_SWAP)
			len = snprintf(buf, size, "overlaps swap %c", q->letter);
		else if (q->srdev[0] != '\0')
			len = snprintf(buf, size, "overlaps softraid %s",
			    q->srdev);
		if (len < 0 || (size_t)len >= size)
			snprintf(buf, size, "overlaps %c", q->letter);
	} else if ((q->use & DT_USE_MOUNTED) && q->mount[0] != '\0')
		note(buf, size, "overlaps %c, which is mounted on %s: %s",
		    q->letter, q->mount, harm);
	else if (q->use & DT_USE_SWAP)
		note(buf, size, "overlaps %c, which is swap in use: %s",
		    q->letter, harm);
	else if (q->srdev[0] != '\0')
		note(buf, size, "overlaps %c, a chunk of softraid volume %s: %s",
		    q->letter, q->srdev, harm);
	else
		note(buf, size, "overlaps %c, which is in use: %s", q->letter,
		    harm);
}

void
dt_part_notes(const struct dt_disk *d, const struct dt_part *p, char *buf,
    size_t size)
{
	char others[DT_MAXPART + 1];
	int i, n = 0;

	buf[0] = '\0';
	plan_note(buf, size, p->plan, p->planfs);
	if (p->origin == DT_FROM_OUTER)
		note(buf, size, "from %s %d", what(d), d->outer[p->outer].index);
	else if (p->origin == DT_STALE)
		note(buf, size, "%s", d->table == DT_TAB_NONE ? "stale: outside "
		    "the OpenBSD area" : "stale: no entry of the table");
	if (p->use & DT_USE_MOUNTED)
		note(buf, size, "%s", "in use: mounted");
	if (p->use & DT_USE_SWAP)
		note(buf, size, "%s", "in use: swap");
	if (p->fstype == FS_RAID || (p->use & DT_USE_RAID))
		sr_notes(d, p, buf, size);
	/* The letter in use comes in its own note, below */
	for (i = 0; p->overlaps[i] != '\0'; i++)
		if (p->overlaps[i] != p->busy)
			others[n++] = p->overlaps[i];
	others[n] = '\0';
	if ((p->issues & DT_ISS_OVERLAP) && n > 0)
		note(buf, size, "overlaps %s", others);
	if ((p->issues & DT_ISS_INUSE) && p->busy != 0)
		busy_note(d, p, 0, buf, size);
	else if (p->issues & DT_ISS_INUSE)
		note(buf, size, "%s", "overlaps data in use");
	else if (p->issues & DT_ISS_ONC)
		note(buf, size, "%s", "lies on the filesystem on c");
	if ((p->issues & DT_ISS_OUTSIDE) && p->origin == DT_OWN)
		note(buf, size, "%s", "partly outside the OpenBSD area");
	if (p->issues & DT_ISS_PASTEND)
		note(buf, size, "%s", "goes past the end of the disk");
	if (p->fs.label[0] != '\0')
		note(buf, size, "label \"%s\"", p->fs.label);
	if (p->fs.problem[0] != '\0')
		note(buf, size, "%s", p->fs.problem);
}

/* Rows. */

static int
add_row(struct dt_row *rows, int n, int max, int kind, int index, int depth,
    uint64_t start, uint64_t size)
{
	if (n >= max)
		return n;
	rows[n].kind = kind;
	rows[n].index = index;
	rows[n].depth = depth;
	rows[n].start = start;
	rows[n].size = size;
	return n + 1;
}

static int
cmp_row(const void *a, const void *b)
{
	const struct dt_row *x = a, *y = b;

	if (x->start != y->start)
		return x->start < y->start ? -1 : 1;
	/* Entries before free space; then in table order. */
	if (x->kind != y->kind)
		return x->kind < y->kind ? -1 : 1;
	return x->index < y->index ? -1 : x->index > y->index;
}

/* The disklabel partitions and their free space, by offset; c last. */
static int
label_rows(const struct dt_disk *d, struct dt_row *rows, int n, int max,
    int depth)
{
	const struct dt_part *p;
	int i, first = n, c = -1;

	for (i = 0; i < d->npart; i++) {
		p = &d->part[i];
		if (p->letter == 0)
			continue;
		if (p->letter == 'c') {
			c = i;
			continue;
		}
		n = add_row(rows, n, max, DT_ROW_PART, i, depth, p->off,
		    p->size);
	}
	for (i = 0; i < d->nlfree; i++)
		n = add_row(rows, n, max, DT_ROW_LFREE, i, depth,
		    d->lfree[i].start, d->lfree[i].size);
	qsort(rows + first, (size_t)(n - first), sizeof(*rows), cmp_row);
	if (c >= 0)
		n = add_row(rows, n, max, DT_ROW_PART, c, depth, d->part[c].off,
		    d->part[c].size);
	return n;
}

int
dt_view_rows(const struct dt_disk *d, struct dt_row *rows, int max)
{
	struct dt_row top[DT_MAXOUTER + DT_MAXFREE];
	int i, n, ntop = 0, depth;

	n = add_row(rows, 0, max, DT_ROW_DISK, 0, 0, 0, d->nsect);
	if (d->table == DT_TAB_NONE) {
		if (d->haslabel)
			n = label_rows(d, rows, n, max, 0);
		return n;
	}
	for (i = 0; i < d->nouter; i++)
		ntop = add_row(top, ntop, DT_MAXOUTER + DT_MAXFREE,
		    DT_ROW_OUTER, i, 0, d->outer[i].start, d->outer[i].size);
	for (i = 0; i < d->nofree; i++)
		ntop = add_row(top, ntop, DT_MAXOUTER + DT_MAXFREE,
		    DT_ROW_OFREE, i, 0, d->ofree[i].start, d->ofree[i].size);
	qsort(top, (size_t)ntop, sizeof(*top), cmp_row);
	for (i = 0; i < ntop; i++) {
		depth = (top[i].kind == DT_ROW_OUTER && d->table == DT_TAB_MBR &&
		    d->outer[top[i].index].index >= 4) ||
		    (top[i].kind == DT_ROW_OFREE &&
		    d->ofree[top[i].index].logical) ? 1 : 0;
		n = add_row(rows, n, max, top[i].kind, top[i].index, depth,
		    top[i].start, top[i].size);
		if (top[i].kind == DT_ROW_OUTER && top[i].index == d->obsd &&
		    d->haslabel)
			n = label_rows(d, rows, n, max, depth + 1);
	}
	/* A disklabel with no OpenBSD partition in the MBR or GPT. */
	if (d->obsd < 0 && d->haslabel) {
		n = add_row(rows, n, max, DT_ROW_LABEL, 0, 0, d->bstart,
		    d->bend > d->bstart ? d->bend - d->bstart : 0);
		n = label_rows(d, rows, n, max, 1);
	}
	return n;
}

void
dt_row_name(const struct dt_disk *d, const struct dt_row *r, char *buf,
    size_t size)
{
	const struct dt_outer *o;

	switch (r->kind) {
	case DT_ROW_DISK:
		snprintf(buf, size, "%s", "disk");
		break;
	case DT_ROW_OUTER:
		o = &d->outer[r->index];
		snprintf(buf, size, "%*s%s %d%s", 2 * r->depth, "", what(d),
		    o->index, o->active ? "*" : "");
		break;
	case DT_ROW_PART:
		snprintf(buf, size, "%*s%c", 2 * r->depth, "",
		    d->part[r->index].letter);
		break;
	case DT_ROW_LABEL:
		snprintf(buf, size, "%s", "label");
		break;
	default:
		snprintf(buf, size, "%*s%s", 2 * r->depth, "", "free");
		break;
	}
}

void
dt_row_type(const struct dt_disk *d, const struct dt_row *r, char *buf,
    size_t size)
{
	switch (r->kind) {
	case DT_ROW_OUTER:
		dt_outer_type(d, r->index, buf, size);
		break;
	case DT_ROW_PART:
		snprintf(buf, size, "%s", dt_fstype_name(d->part[r->index].fstype));
		break;
	default:
		/* The disk row and the label row: tables, not partitions */
		buf[0] = '\0';
		break;
	}
}

/* The filesystem of a row, or NULL. */
const struct dt_fs *
dt_row_fs(const struct dt_disk *d, const struct dt_row *r)
{
	if (r->kind == DT_ROW_OUTER)
		return &d->outerfs[r->index];
	if (r->kind == DT_ROW_PART)
		return &d->part[r->index].fs;
	return NULL;
}

/* The short form of what the queue does, or 0 when it does nothing. */
static int
plan_flag(char *buf, size_t size, int plan, int planfs)
{
	if (plan & DT_PLAN_RECOVER)
		snprintf(buf, size, "%s", "recovered");
	else if ((plan & DT_PLAN_NEW) && (plan & DT_PLAN_FORMAT))
		snprintf(buf, size, "new %s", dt_fs_name(planfs));
	else if (plan & DT_PLAN_COPY)
		snprintf(buf, size, "%s", "copy");
	else if (plan & DT_PLAN_NEW)
		snprintf(buf, size, "%s", "new");
	else if (plan & DT_PLAN_FORMAT)
		snprintf(buf, size, "format %s", dt_fs_name(planfs));
	else if (plan & DT_PLAN_REPAIR)
		snprintf(buf, size, "%s", "repair");
	else if (plan & DT_PLAN_CHECK)
		snprintf(buf, size, "%s", "check");
	else if (plan & DT_PLAN_MOVE)
		snprintf(buf, size, "%s", "move");
	else if (plan & DT_PLAN_RESIZE)
		snprintf(buf, size, "%s", "resize");
	else if (plan & DT_PLAN_RELABEL)
		snprintf(buf, size, "%s", "relabel");
	else if (plan & DT_PLAN_UUID)
		snprintf(buf, size, "%s", "new uuid");
	else if (plan & DT_PLAN_CHANGED)
		snprintf(buf, size, "%s", "changed");
	else if (plan & DT_PLAN_SOFTRAID)
		snprintf(buf, size, "%s", "softraid");
	else if (plan & DT_PLAN_ATTACH)
		snprintf(buf, size, "%s", "attach");
	else if (plan & DT_PLAN_DETACH)
		snprintf(buf, size, "%s", "detach");
	else
		return 0;
	return 1;
}

/*
 * The short note of a row for the table: the most important note only.
 * *bad is set when the note tells of a fault or a risk.
 */
void
dt_row_flag(const struct dt_disk *d, const struct dt_row *r, char *buf,
    size_t size, int *bad)
{
	const struct dt_part *p;
	const struct dt_outer *o;
	const struct dt_fs *fs = dt_row_fs(d, r);

	buf[0] = '\0';
	*bad = 0;
	if (fs != NULL && fs->problem[0] != '\0') {
		snprintf(buf, size, "%s", "filesystem fault");
		*bad = 1;
	}
	switch (r->kind) {
	case DT_ROW_DISK:
		disk_table(d, 1, buf, size);
		if (d->nwarn > 0) {
			note(buf, size, "%d warning%s", d->nwarn,
			    d->nwarn == 1 ? "" : "s");
			*bad = 1;
		}
		return;
	case DT_ROW_OUTER:
		if (*bad)
			return;
		o = &d->outer[r->index];
		if (plan_flag(buf, size, o->plan, o->planfs)) {
			/* A new OpenBSD entry: its letters are in it. */
			if (o->openbsd && d->haslabel && strcmp(buf, "new") == 0)
				snprintf(buf, size, "%s", "new, disklabel");
			return;
		}
		if (o->openbsd)
			snprintf(buf, size, "%s", d->haslabel ? "disklabel" :
			    "no disklabel");
		else if (o->letter != 0)
			snprintf(buf, size, "letter %c", o->letter);
		else if (o->extended)
			snprintf(buf, size, "%s", "extended");
		return;
	case DT_ROW_PART:
		break;
	case DT_ROW_LABEL:
		snprintf(buf, size, "%s", "disklabel");
		return;
	default:
		return;
	}
	p = &d->part[r->index];
	if ((p->issues & DT_ISS_INUSE) && p->busy != 0) {
		busy_note(d, p, 1, buf, size);
		*bad = 1;
	} else if (p->issues & DT_ISS_INUSE) {
		snprintf(buf, size, "%s", "on data in use");
		*bad = 1;
	} else if (p->issues & DT_ISS_ONC) {
		snprintf(buf, size, "%s", "overlaps c");
		*bad = 1;
	} else if (p->issues & DT_ISS_PASTEND) {
		snprintf(buf, size, "%s", "past disk end");
		*bad = 1;
	} else if (p->origin == DT_STALE) {
		snprintf(buf, size, "%s", "stale");
		*bad = 1;
	} else if (p->issues & DT_ISS_OVERLAP) {
		snprintf(buf, size, "overlaps %s", p->overlaps);
		*bad = 1;
	} else if ((p->issues & DT_ISS_OUTSIDE) && p->origin == DT_OWN) {
		snprintf(buf, size, "%s", "outside area");
		*bad = 1;
	} else if (*bad)
		return;
	else if (plan_flag(buf, size, p->plan, p->planfs))
		return;
	else if (p->use & DT_USE_MOUNTED)
		snprintf(buf, size, "%s", "mounted");
	else if (p->use & DT_USE_SWAP)
		snprintf(buf, size, "%s", "swap in use");
	else if (p->use & DT_USE_RAID)
		snprintf(buf, size, "%s", "softraid");
	else if (p->origin == DT_FROM_OUTER)
		snprintf(buf, size, "from %s %d", what(d),
		    d->outer[p->outer].index);
}

/* The full notes of a row, for the status line. */
void
dt_row_notes(const struct dt_disk *d, const struct dt_row *r, char *buf,
    size_t size)
{
	buf[0] = '\0';
	switch (r->kind) {
	case DT_ROW_DISK:
		disk_table(d, 0, buf, size);
		if (d->nwarn > 0)
			note(buf, size, "%llu sectors of %u bytes; %d "
			    "warning%s: press i to read %s",
			    (unsigned long long)d->nsect, d->secsize, d->nwarn,
			    d->nwarn == 1 ? "" : "s",
			    d->nwarn == 1 ? "it" : "them");
		else
			note(buf, size, "%llu sectors of %u bytes; no "
			    "warnings", (unsigned long long)d->nsect,
			    d->secsize);
		break;
	case DT_ROW_OUTER:
		dt_outer_notes(d, r->index, buf, size);
		break;
	case DT_ROW_PART:
		dt_part_notes(d, &d->part[r->index], buf, size);
		break;
	case DT_ROW_LABEL:
		snprintf(buf, size, "disklabel in sector %llu, with no OpenBSD "
		    "partition in the %s", (unsigned long long)d->labelsect,
		    what(d));
		break;
	default:
		break;
	}
}

/* The bar. */

/* Rows that the bar shows: not the containers, and not c without data. */
static int
bar_row(const struct dt_disk *d, const struct dt_row *r)
{
	const struct dt_part *p;
	const struct dt_outer *o;

	switch (r->kind) {
	case DT_ROW_OUTER:
		o = &d->outer[r->index];
		/* The 0xEE entry of a hybrid MBR covers all the others. */
		if (d->table == DT_TAB_MBR && o->mbrtype == 0xee)
			return 0;
		return !o->extended && !(o->openbsd && d->haslabel);
	case DT_ROW_PART:
		p = &d->part[r->index];
		if (p->size == 0 || p->origin == DT_FROM_OUTER)
			return 0;
		if (p->letter == 'c')
			return p->fs.kind != DT_FS_NONE || p->use != 0;
		return 1;
	case DT_ROW_OFREE:
	case DT_ROW_LFREE:
		return 1;
	default:
		return 0;
	}
}

static int
cell(uint64_t sector, uint64_t nsect, int width)
{
	double x = (double)sector * width / (double)nsect;

	return x > width ? width : (int)(x + 0.5);
}

/*
 * The segments of the bar, width cells for the whole disk, in the order
 * to draw them: free space first, then c (when it holds data), then the
 * rest, so that a partition is drawn over free space and over c. A segment
 * has one cell at least.
 */
int
dt_view_bar(const struct dt_disk *d, const struct dt_row *rows, int nrows,
    int width, struct dt_seg *segs, int max)
{
	const struct dt_row *r;
	int i, pass, n = 0, x0, x1, order;

	if (d->nsect == 0 || width <= 0)
		return 0;
	for (pass = 0; pass < 3; pass++)
		for (i = 0; i < nrows && n < max; i++) {
			r = &rows[i];
			if (!bar_row(d, r))
				continue;
			if (r->kind == DT_ROW_OFREE || r->kind == DT_ROW_LFREE)
				order = 0;
			else if (r->kind == DT_ROW_PART &&
			    d->part[r->index].letter == 'c')
				order = 1;
			else
				order = 2;
			if (order != pass)
				continue;
			if (r->start >= d->nsect)
				continue;
			x0 = cell(r->start, d->nsect, width);
			x1 = cell(r->start + r->size, d->nsect, width);
			if (x0 >= width)
				x0 = width - 1;
			if (x1 <= x0)
				x1 = x0 + 1;
			segs[n].x0 = x0;
			segs[n].x1 = x1;
			segs[n].row = i;
			n++;
		}
	return n;
}

/*
 * Is row r marked in the bar when row sel is selected? A row marks itself;
 * a container (the disk, the OpenBSD area, an extended entry, c) marks the
 * rows inside it; a letter from the MBR or GPT marks its entry.
 */
int
dt_bar_marked(const struct dt_disk *d, const struct dt_row *rows, int sel,
    int r)
{
	const struct dt_row *s = &rows[sel], *x = &rows[r];
	const struct dt_part *p;
	const struct dt_outer *o;

	if (r == sel)
		return 1;
	switch (s->kind) {
	case DT_ROW_DISK:
	case DT_ROW_LABEL:
		break;
	case DT_ROW_OUTER:
		o = &d->outer[s->index];
		if (o->extended || o->openbsd)
			break;
		return 0;
	case DT_ROW_PART:
		p = &d->part[s->index];
		if (p->origin == DT_FROM_OUTER)
			return x->kind == DT_ROW_OUTER && x->index == p->outer;
		if (p->letter == 'c')
			break;
		return 0;
	default:
		return 0;
	}
	return x->start >= s->start && x->start + x->size <= s->start + s->size;
}

/* The text of a bar segment: the letter and mount point, or the type. */
void
dt_seg_text(const struct dt_disk *d, const struct dt_row *r, char *buf,
    size_t size)
{
	const struct dt_part *p;
	const struct dt_fs *fs;
	char typ[48];

	buf[0] = '\0';
	if (r->kind == DT_ROW_PART) {
		p = &d->part[r->index];
		if (p->mount[0] != '\0')
			snprintf(buf, size, "%c %s", p->letter, p->mount);
		else if (p->fstype == FS_SWAP)
			snprintf(buf, size, "%c swap", p->letter);
		else
			snprintf(buf, size, "%c", p->letter);
	} else if (r->kind == DT_ROW_OUTER) {
		fs = &d->outerfs[r->index];
		if (fs->label[0] != '\0')
			snprintf(buf, size, "%s", fs->label);
		else {
			dt_outer_type(d, r->index, typ, sizeof(typ));
			snprintf(buf, size, "%s", d->table == DT_TAB_MBR &&
			    strlen(typ) > 3 ? typ + 3 : typ);
		}
	}
}

/* Info. */

static int info_line(char (*)[DT_INFOLEN], int, int, const char *, ...)
    __attribute__((__format__(__printf__, 4, 5)));

static int
info_line(char (*out)[DT_INFOLEN], int n, int max, const char *fmt, ...)
{
	va_list ap;

	if (n >= max)
		return n;
	va_start(ap, fmt);
	vsnprintf(out[n], DT_INFOLEN, fmt, ap);
	va_end(ap);
	return n + 1;
}

/* "place: sectors 1 to 123 (123 sectors, 61.5K)" */
static int
info_extent(const struct dt_disk *d, char (*out)[DT_INFOLEN], int n, int max,
    const char *what_, uint64_t start, uint64_t size)
{
	char hs[16];

	dt_human(size * d->secsize, hs, sizeof(hs));
	return info_line(out, n, max, "%s: sectors %llu to %llu (%llu "
	    "sectors, %s)", what_, (unsigned long long)start,
	    (unsigned long long)(size > 0 ? start + size - 1 : start),
	    (unsigned long long)size, hs);
}

static int
info_fs(char (*out)[DT_INFOLEN], int n, int max, const struct dt_fs *fs)
{
	char a[16], b[16], c[16];

	if (fs->kind == DT_FS_NONE)
		return info_line(out, n, max, "%s", "filesystem: none found");
	if (fs->have_space) {
		dt_human(fs->size, a, sizeof(a));
		dt_human(fs->size - fs->free, b, sizeof(b));
		dt_human(fs->free, c, sizeof(c));
		n = info_line(out, n, max, "filesystem: %s of %s, %s used, %s "
		    "free", dt_fs_name(fs->kind), a, b, c);
	} else
		n = info_line(out, n, max, "filesystem: %s",
		    dt_fs_name(fs->kind));
	if (fs->label[0] != '\0')
		n = info_line(out, n, max, "label: \"%s\"", fs->label);
	if (fs->uuid[0] != '\0')
		n = info_line(out, n, max, "%s: %s", fs->kind == DT_FS_FAT12 ||
		    fs->kind == DT_FS_FAT16 || fs->kind == DT_FS_FAT32 ?
		    "volume ID" : "UUID", strcmp(fs->uuid, "new") == 0 ?
		    "a new one (queued)" : fs->uuid);
	if (fs->problem[0] != '\0')
		n = info_line(out, n, max, "fault: %s", fs->problem);
	return n;
}

/* The notes, one on each line, without those that info_fs() shows. */
static int
info_notes(char (*out)[DT_INFOLEN], int n, int max, char *notes,
    const struct dt_fs *fs)
{
	char *p, *s;
	int first = 1;

	for (p = notes; (s = strsep(&p, ";")) != NULL;) {
		while (*s == ' ')
			s++;
		if (*s == '\0' || strncmp(s, "label \"", 7) == 0 ||
		    strncmp(s, "name \"", 6) == 0 ||
		    strcmp(s, fs->problem) == 0)
			continue;
		if (first)
			n = info_line(out, n, max, "%s", "");
		first = 0;
		n = info_line(out, n, max, "- %s", s);
	}
	return n;
}

/*
 * The lines of the info dialogue for one row, and its title. Returns the
 * number of lines.
 */
int
dt_view_info(const struct dt_disk *d, const struct dt_row *r, char *title,
    size_t tsize, char (*out)[DT_INFOLEN], int max)
{
	static const char *tables[] = { "none", "MBR", "GPT" };
	const struct dt_outer *o;
	const struct dt_part *p;
	char buf[DT_INFOLEN], hs[16];
	int i, n = 0;

	switch (r->kind) {
	case DT_ROW_DISK:
		snprintf(title, tsize, "disk %s", d->name);
		dt_human(d->nsect * d->secsize, hs, sizeof(hs));
		n = info_line(out, n, max, "size: %llu sectors of %u bytes (%s)",
		    (unsigned long long)d->nsect, d->secsize, hs);
		n = info_line(out, n, max, "table: %s",
		    tables[d->table]);
		if (d->table == DT_TAB_GPT) {
			n = info_line(out, n, max, "GPT disk guid: %s",
			    d->diskguid);
			n = info_line(out, n, max, "GPT usable sectors: %llu to "
			    "%llu", (unsigned long long)d->gpt_first,
			    (unsigned long long)d->gpt_last);
			n = info_line(out, n, max, "GPT backup header: sector "
			    "%llu", (unsigned long long)d->gpt_alt);
		}
		if (d->haslabel) {
			n = info_line(out, n, max, "disklabel: sector %llu, "
			    "duid %s", (unsigned long long)d->labelsect,
			    d->duid);
			n = info_line(out, n, max, "label type \"%s\", pack "
			    "\"%s\"", d->typename, d->packname);
			n = info_extent(d, out, n, max, "OpenBSD area",
			    d->bstart, d->bend > d->bstart ?
			    d->bend - d->bstart : 0);
		} else
			n = info_line(out, n, max, "disklabel: none (looked in "
			    "sector %llu)", (unsigned long long)d->labelsect);
		dt_vol_line(d, buf, sizeof(buf));
		if (buf[0] != '\0')
			n = info_line(out, n, max, "%s", buf);
		if (d->nwarn > 0) {
			n = info_line(out, n, max, "%s", "");
			for (i = 0; i < d->nwarn; i++)
				n = info_line(out, n, max, "warning: %s",
				    d->warn[i]);
		}
		break;
	case DT_ROW_OUTER:
		o = &d->outer[r->index];
		snprintf(title, tsize, "%s entry %d", what(d), o->index);
		dt_outer_type(d, r->index, buf, sizeof(buf));
		if (d->table == DT_TAB_GPT) {
			n = info_line(out, n, max, "type: %s", buf);
			n = info_line(out, n, max, "type guid: %s", o->type);
			n = info_line(out, n, max, "unique guid: %s", o->guid);
			n = info_line(out, n, max, "name: \"%s\"", o->name);
			n = info_line(out, n, max, "attributes: 0x%llx%s",
			    (unsigned long long)o->attrs, o->active ?
			    " (bootable)" : "");
		} else {
			n = info_line(out, n, max, "type: %s", buf);
			n = info_line(out, n, max, "active: %s", o->active ?
			    "yes" : "no");
		}
		n = info_extent(d, out, n, max, "place", o->start, o->size);
		n = info_fs(out, n, max, &d->outerfs[r->index]);
		dt_outer_notes(d, r->index, buf, sizeof(buf));
		n = info_notes(out, n, max, buf, &d->outerfs[r->index]);
		break;
	case DT_ROW_PART:
		p = &d->part[r->index];
		snprintf(title, tsize, "partition %c", p->letter);
		if (p->fstype == FS_BSDFFS && p->fragblock != 0)
			n = info_line(out, n, max, "fstype: %s, fsize %u, bsize "
			    "%u, cpg %u", dt_fstype_name(p->fstype),
			    (unsigned)DISKLABELV1_FFS_FSIZE(p->fragblock),
			    (unsigned)DISKLABELV1_FFS_BSIZE(p->fragblock),
			    (unsigned)p->cpg);
		else
			n = info_line(out, n, max, "fstype: %s",
			    dt_fstype_name(p->fstype));
		n = info_extent(d, out, n, max, "place", p->off, p->size);
		n = info_fs(out, n, max, &p->fs);
		if (p->mount[0] != '\0')
			n = info_line(out, n, max, "mount point: %s (%s)",
			    p->mount, p->mounted ? "mounted" : "in fstab");
		dt_sr_line(p, buf, sizeof(buf));
		if (buf[0] != '\0')
			n = info_line(out, n, max, "%s", buf);
		dt_part_notes(d, p, buf, sizeof(buf));
		n = info_notes(out, n, max, buf, &p->fs);
		break;
	case DT_ROW_LABEL:
		snprintf(title, tsize, "%s", "disklabel");
		dt_row_notes(d, r, buf, sizeof(buf));
		n = info_line(out, n, max, "%s", buf);
		n = info_extent(d, out, n, max, "OpenBSD area", r->start,
		    r->size);
		break;
	default:
		snprintf(title, tsize, "%s", "free space");
		n = info_extent(d, out, n, max, "place", r->start, r->size);
		n = info_line(out, n, max, "%s", r->kind == DT_ROW_LFREE ?
		    "in the OpenBSD area, outside every partition" :
		    "outside every entry of the table");
		break;
	}
	return n;
}
