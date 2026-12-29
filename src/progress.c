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
 * progress.c: the progress line of a base tool that Apply runs, when the
 * output of disktool is a terminal (Phase 10). The tool writes to a pipe;
 * dt_prog_feed takes its output as it comes, gives back each line as the
 * tool would show it on a terminal, and finds in it how far the tool is.
 * What each tool tells comes from spike P1:
 *
 *   newfs         "16 cylinder groups", then one backup superblock for
 *                 each group as it writes it
 *   newfs_ext2fs  "using 24 block groups", then the backups of groups 1
 *                 and up
 *   fsck_ffs      "** Phase N" for each of its 5 phases
 *   e2fsck -C 0   "Pass N:", and a percentage between ^A and ^B
 *   resize2fs -p  "Begin pass N (max = M)", then 40 X for each pass,
 *                 after 40 backspaces
 *
 * The other tools tell nothing: the line shows the time only. Nothing here
 * guesses a figure from sizes.
 */
#include <sys/types.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disktool.h"

static const char *
base(const char *path)
{
	const char *s = strrchr(path, '/');

	return s != NULL && s[1] != '\0' ? s + 1 : path;
}

void
dt_prog_init(struct dt_prog *p, char *const argv[])
{
	const char *name = base(argv[0]);
	int i;

	memset(p, 0, sizeof(*p));
	dt_strlcpy(p->name, name, sizeof(p->name));
	for (i = 1; argv[i] != NULL; i++)
		;
	if (i > 1)
		dt_strlcpy(p->target, argv[i - 1], sizeof(p->target));
	if (strcmp(name, "newfs") == 0)
		p->tool = DT_PROG_NEWFS;
	else if (strcmp(name, "newfs_ext2fs") == 0)
		p->tool = DT_PROG_EXT2;
	else if (strcmp(name, "fsck_ffs") == 0)
		p->tool = DT_PROG_FSCK;
	else if (strcmp(name, "e2fsck") == 0)
		p->tool = DT_PROG_E2FSCK;
	else if (strcmp(name, "resize2fs") == 0)
		p->tool = DT_PROG_RESIZE2FS;
	else
		p->tool = DT_PROG_TIME;
	p->pct = -1;
}

/* A piece of text with no control character in it: what does it tell? */
static void
segment(struct dt_prog *p)
{
	const char *s = p->seg, *t;
	int a, b;

	p->seg[p->seglen] = '\0';
	p->seglen = 0;
	if (*s == '\0')
		return;
	if (strstr(s, "super-block backups") != NULL)
		p->header = 1;
	switch (p->tool) {
	case DT_PROG_NEWFS:
		if (sscanf(s, "%d cylinder groups", &a) == 1 && a > 0)
			p->total = a;
		break;
	case DT_PROG_EXT2:
		if ((t = strstr(s, "using ")) != NULL &&
		    sscanf(t, "using %d block groups", &a) == 1 && a > 0)
			p->total = a;
		break;
	case DT_PROG_FSCK:
		if ((t = strstr(s, "** Phase ")) != NULL &&
		    sscanf(t, "** Phase %d", &a) == 1)
			p->phase = a;
		break;
	case DT_PROG_E2FSCK:
		if (sscanf(s, "Pass %d:", &a) == 1)
			p->pass = a;
		/* "/dev/sd1d: |=====       / 23.3%": the last number. */
		if ((t = strrchr(s, '%')) != NULL) {
			while (t > s && (t[-1] == '.' || (t[-1] >= '0' &&
			    t[-1] <= '9')))
				t--;
			if (sscanf(t, "%d", &a) == 1 && a >= 0 && a <= 100)
				p->pct = a;
		}
		break;
	case DT_PROG_RESIZE2FS:
		if (sscanf(s, "Begin pass %d (max = %d)", &a, &b) == 2) {
			p->pass = a;
			p->nx = 0;
		}
		break;
	}
}

static void
end_line(struct dt_prog *p, void (*emit)(const char *, void *), void *arg)
{
	p->line[p->len] = '\0';
	emit(p->line, arg);
	p->len = p->pos = 0;
	p->xmode = 0;
}

/*
 * Takes n more bytes of the output of the tool. Each line that ends goes
 * to emit, as a terminal would show it: a carriage return and a backspace
 * move back over the line, and what is between ^A and ^B (the bar of
 * e2fsck) does not show.
 */
void
dt_prog_feed(struct dt_prog *p, const char *buf, size_t n,
    void (*emit)(const char *, void *), void *arg)
{
	size_t i;
	unsigned char c;

	for (i = 0; i < n; i++) {
		c = (unsigned char)buf[i];
		if (c >= ' ' || c == '\t') {
			if (p->seglen < sizeof(p->seg) - 1)
				p->seg[p->seglen++] = (char)c;
			/* The backups, as each one comes. */
			if ((p->tool == DT_PROG_NEWFS ||
			    p->tool == DT_PROG_EXT2) && p->header) {
				if (c >= '0' && c <= '9' && !p->indigit)
					p->done++;
				p->indigit = c >= '0' && c <= '9';
			}
			if (p->tool == DT_PROG_RESIZE2FS && p->xmode &&
			    c == 'X')
				p->nx++;
			if (p->hidden)
				continue;
			if (p->pos >= sizeof(p->line) - 1)
				end_line(p, emit, arg);
			p->line[p->pos++] = (char)c;
			if (p->pos > p->len)
				p->len = p->pos;
			continue;
		}
		segment(p);
		p->indigit = 0;
		switch (c) {
		case '\n':
			if (!p->hidden)
				end_line(p, emit, arg);
			break;
		case '\r':
			p->pos = 0;
			break;
		case '\b':
			if (p->pos > 0)
				p->pos--;
			p->xmode = 1;
			break;
		case 1:
			p->hidden = 1;
			break;
		case 2:
			p->hidden = 0;
			break;
		default:
			break;
		}
	}
}

/* The end of the output: a last line with no newline, if there is one. */
void
dt_prog_flush(struct dt_prog *p, void (*emit)(const char *, void *),
    void *arg)
{
	segment(p);
	if (p->len > 0)
		end_line(p, emit, arg);
}

/* "newfs /dev/rsd1d: 12 of 16 cylinder groups, 1m 20s" */
void
dt_prog_text(const struct dt_prog *p, long secs, char *buf, size_t size)
{
	char how[64] = "", when[32];
	int done;

	switch (p->tool) {
	case DT_PROG_NEWFS:
		if (p->total > 0)
			snprintf(how, sizeof(how), "%d of %d cylinder groups, ",
			    p->done < p->total ? p->done : p->total, p->total);
		break;
	case DT_PROG_EXT2:
		/* Group 0 has no backup in the list. */
		done = p->done > 0 ? p->done + 1 : 0;
		if (p->total > 0)
			snprintf(how, sizeof(how), "%d of %d block groups, ",
			    done < p->total ? done : p->total, p->total);
		break;
	case DT_PROG_FSCK:
		if (p->phase > 0)
			snprintf(how, sizeof(how), "phase %d of 5, ", p->phase);
		break;
	case DT_PROG_E2FSCK:
		if (p->pass > 0 && p->pct >= 0)
			snprintf(how, sizeof(how), "pass %d of 5, %d%%, ",
			    p->pass, p->pct);
		else if (p->pass > 0)
			snprintf(how, sizeof(how), "pass %d of 5, ", p->pass);
		break;
	case DT_PROG_RESIZE2FS:
		if (p->pass > 0)
			snprintf(how, sizeof(how), "pass %d, %d%%, ", p->pass,
			    p->nx >= 40 ? 100 : p->nx * 100 / 40);
		break;
	default:
		break;
	}
	if (secs < 60)
		snprintf(when, sizeof(when), "%lds", secs);
	else if (secs < 3600)
		snprintf(when, sizeof(when), "%ldm %lds", secs / 60, secs % 60);
	else
		snprintf(when, sizeof(when), "%ldh %ldm", secs / 3600,
		    secs / 60 % 60);
	snprintf(buf, size, "%s%s%s: %s%s", p->name, p->target[0] ? " " : "",
	    p->target, how, when);
}
