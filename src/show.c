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
 * show.c: "disktool show": one disk as text. The outer table first, then
 * the disklabel, then the warnings. Sizes in sectors, and in K, M, G as
 * disklabel -h shows them.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "disktool.h"

/* printf(3) for one line or more, without blanks at the ends of lines. */
static void line(const char *, ...) __attribute__((__format__(__printf__, 1, 2)));

static void
line(const char *fmt, ...)
{
	char buf[1024], *p, *e;
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	for (p = buf; *p != '\0'; p = e + 1) {
		if ((e = strchr(p, '\n')) == NULL)
			e = p + strlen(p);
		{
			char *t = e;

			while (t > p && t[-1] == ' ')
				t--;
			fwrite(p, 1, (size_t)(t - p), stdout);
		}
		if (*e == '\0')
			break;
		putchar('\n');
	}
}

static const char *
hsize(uint64_t sectors, uint32_t secsize, char *buf, size_t len)
{
	dt_human(sectors * secsize, buf, len);
	return buf;
}

/* The place of entry i in index order. */
static int
rank(const struct dt_disk *d, int i)
{
	int j, r = 0;

	for (j = 0; j < d->nouter; j++)
		if (d->outer[j].index < d->outer[i].index ||
		    (d->outer[j].index == d->outer[i].index && j < i))
			r++;
	return r;
}

static void
show_outer(const struct dt_disk *d, int verbose)
{
	const struct dt_outer *o;
	char idx[16], hs[16], typ[48], notes[512];
	int i, j, k;

	line("  %-4s %-19s %12s %12s %8s  %-6s %s\n",
	    d->table == DT_TAB_GPT ? "GPT" : "MBR", "type", "start", "size", "",
	    "fs", "notes");
	/* In index order: the queue adds entries at the end of outer[]. */
	for (k = 0; k < d->nouter; k++) {
		for (i = 0, j = 0; j < d->nouter; j++)
			if (rank(d, j) == k)
				i = j;
		o = &d->outer[i];
		snprintf(idx, sizeof(idx), "%d%s", o->index,
		    o->active ? "*" : "");
		dt_outer_type(d, i, typ, sizeof(typ));
		dt_outer_notes(d, i, notes, sizeof(notes));
		line("  %-4s %-19.19s %12llu %12llu %8s  %-6s %s\n", idx, typ,
		    (unsigned long long)o->start, (unsigned long long)o->size,
		    hsize(o->size, d->secsize, hs, sizeof(hs)),
		    dt_fs_name(d->outerfs[i].kind), notes);
		if (verbose && d->table == DT_TAB_GPT)
			line("       type %s guid %s attrs 0x%llx\n", o->type,
			    o->guid, (unsigned long long)o->attrs);
	}
	for (i = 0; i < d->nofree; i++)
		line("  %-4s %-19s %12llu %12llu %8s%s\n", "free", "",
		    (unsigned long long)d->ofree[i].start,
		    (unsigned long long)d->ofree[i].size,
		    hsize(d->ofree[i].size, d->secsize, hs, sizeof(hs)),
		    d->ofree[i].logical ? "         logical" : "");
}

static void
show_label(const struct dt_disk *d, int verbose)
{
	const struct dt_part *p;
	char hs[16], used[16], fr[16], notes[512], sr[256];
	int i;

	line("\n");
	if (!d->haslabel && d->labelback && d->obsd >= 0) {
		line("  the disklabel in sector %llu shows after Apply\n",
		    (unsigned long long)(d->outer[d->obsd].start + 1));
		return;
	}
	if (!d->haslabel) {
		line("  no disklabel (looked in sector %llu)\n",
		    (unsigned long long)d->labelsect);
		return;
	}
	line("  %sdisklabel in sector %llu: OpenBSD area %llu to %llu (%s)\n",
	    d->newlabel ? "new " : "",
	    (unsigned long long)d->labelsect, (unsigned long long)d->bstart,
	    (unsigned long long)d->bend,
	    hsize(d->bend > d->bstart ? d->bend - d->bstart : 0, d->secsize,
	    hs, sizeof(hs)));
	line("  %-4s %-7s %12s %12s %8s  %-6s %8s %8s  %-12s %s\n", "part",
	    "fstype", "offset", "size", "", "fs", "used", "free", "mount",
	    "notes");
	for (i = 0; i < d->npart; i++) {
		p = &d->part[i];
		if (p->letter == 0)
			continue;
		dt_part_notes(d, p, notes, sizeof(notes));
		used[0] = fr[0] = '\0';
		if (p->fs.have_space) {
			dt_human(p->fs.size - p->fs.free, used, sizeof(used));
			dt_human(p->fs.free, fr, sizeof(fr));
		}
		line("  %-4c %-7.7s %12llu %12llu %8s  %-6s %8s %8s  %-12s %s\n",
		    p->letter, dt_fstype_name(p->fstype),
		    (unsigned long long)p->off, (unsigned long long)p->size,
		    hsize(p->size, d->secsize, hs, sizeof(hs)),
		    dt_fs_name(p->fs.kind), used, fr, p->mount, notes);
		dt_sr_line(p, sr, sizeof(sr));
		if (verbose && sr[0] != '\0')
			line("       %s\n", sr);
	}
	for (i = 0; i < d->nlfree; i++)
		line("  %-4s %-7s %12llu %12llu %8s\n", "free", "",
		    (unsigned long long)d->lfree[i].start,
		    (unsigned long long)d->lfree[i].size,
		    hsize(d->lfree[i].size, d->secsize, hs, sizeof(hs)));
}

void
dt_show(const struct dt_disk *d, int verbose)
{
	static const char *tables[] = { "no table", "MBR", "GPT" };
	char hs[16], vl[512];
	int i;

	line("%s: %llu sectors of %u bytes (%s), %s%s\n", d->name,
	    (unsigned long long)d->nsect, d->secsize,
	    hsize(d->nsect, d->secsize, hs, sizeof(hs)), d->newtable ?
	    "new " : "", tables[d->table]);
	if (d->haslabel && d->duid[0] != '\0')
		line("  duid %s\n", d->duid);
	dt_vol_line(d, vl, sizeof(vl));
	if (vl[0] != '\0')
		line("  %s\n", vl);
	if (verbose) {
		if (d->haslabel)
			line("  label type \"%s\", pack \"%s\"\n", d->typename,
			    d->packname);
		if (d->table == DT_TAB_GPT)
			line("  GPT disk guid %s, usable %llu to %llu, backup "
			    "header %llu\n", d->diskguid,
			    (unsigned long long)d->gpt_first,
			    (unsigned long long)d->gpt_last,
			    (unsigned long long)d->gpt_alt);
	}
	if (d->table != DT_TAB_NONE) {
		line("\n");
		show_outer(d, verbose);
	}
	show_label(d, verbose);
	if (d->nwarn > 0)
		line("\n");
	for (i = 0; i < d->nwarn; i++)
		line("  warning: %s\n", d->warn[i]);
}
