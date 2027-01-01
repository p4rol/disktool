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
 * tui.c: the screen. Line 0 is the title and the disk list, lines 1 to 3
 * the bar, line 4 the table header, then the table, the status line (all
 * notes of the selected row) and the keys. All text comes from view.c.
 *
 * Two rules from spike S2: the selection uses a colour pair when there are
 * colours and reverse video when there are none, never both; and the bar
 * uses spaces with a background colour, never block characters.
 */
#include <sys/types.h>
#include <sys/disklabel.h>
#include <sys/wait.h>

#include <curses.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "disktool.h"

#define MINCOLS		80
#define MINLINES	24
#define TABLE_Y		5	/* first line of the table */

enum { P_SEL = 1, P_SEGA, P_SEGB, P_SEGBAD, P_BAD };

#ifndef CTRL
#define CTRL(c)		((c) & 0x1f)
#endif
#define KEY_ESC		27

struct tui {
	struct dt_disk	*disks;		/* as read */
	struct dt_disk	*pv;		/* the preview: after the queue */
	struct dt_queue	*q;		/* the queue of each disk */
	int		 ndisks;
	int		 cur;
	int		*sel;		/* selected row of each disk */
	int		*top;		/* first row shown of each disk */
	struct dt_row	 rows[DT_MAXROW];
	int		 nrows;
	int		 colours;
	int		 now;		/* show the disk as it is now */
	char		 msg[256];	/* for the status line, until a key */
	int		 msgbad;
	int		 field;		/* the form's field at its last enter */
	const char	*ok;		/* what enter does in the form, if not
					   "queue it" */
	char		 known[1024];	/* hw.disknames at the start: ",sd0,"
					   */
	int		 watch;		/* the watcher's pipe, or -1 (D23) */
	int		 based;		/* its first list came */
	char		 last[1024];	/* its last list */
};

/* The disk on the screen: the preview, or the disk as it is now. */
static struct dt_disk *
view(const struct tui *t)
{
	return t->now ? &t->disks[t->cur] : &t->pv[t->cur];
}

static void message(struct tui *, int, const char *, ...)
    __attribute__((__format__(__printf__, 3, 4)));

static void
message(struct tui *t, int bad, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(t->msg, sizeof(t->msg), fmt, ap);
	va_end(ap);
	t->msgbad = bad;
}

static attr_t
sel_attr(const struct tui *t)
{
	return t->colours ? COLOR_PAIR(P_SEL) : A_REVERSE;
}

static attr_t
bad_attr(const struct tui *t)
{
	return t->colours ? COLOR_PAIR(P_BAD) : A_BOLD;
}

static const char *
base(const char *path)
{
	const char *s = strrchr(path, '/');

	return s != NULL && s[1] != '\0' ? s + 1 : path;
}

/* Writes s at y, x, at most n cells, then blanks to n cells. */
static void
put(int y, int x, int n, const char *s)
{
	int len;

	if (n <= 0)
		return;
	len = (int)strlen(s);
	if (len > n)
		len = n;
	mvaddnstr(y, x, s, len);
	for (; len < n; len++)
		addch(' ');
}

static void
load_rows(struct tui *t)
{
	t->nrows = dt_view_rows(view(t), t->rows, DT_MAXROW);
	if (t->sel[t->cur] >= t->nrows)
		t->sel[t->cur] = t->nrows - 1;
}

static void
draw_title(const struct tui *t)
{
	const struct dt_disk *d = view(t);
	static const char *tables[] = { "no table", "MBR", "GPT" };
	char left[256], hs[16], list[512], one[64];
	int i, x, len;

	dt_human(d->nsect * d->secsize, hs, sizeof(hs));
	snprintf(left, sizeof(left), " disktool  %s  %s%s  %s%s%s%s%s%s",
	    base(d->name), hs, d->unplugged ? "  unplugged" : "",
	    d->newtable ? "new " : "", tables[d->table],
	    d->haslabel ? "  duid " : "", !d->haslabel ? "" :
	    d->duid[0] != '\0' ? d->duid : "<new duid>",
	    d->isvol ? "  softraid " : "",
	    d->isvol ? dt_sr_level((uint32_t)d->vol.level) : "");
	move(0, 0);
	clrtoeol();
	attron(A_BOLD);
	put(0, 0, COLS, left);
	attroff(A_BOLD);
	if (t->ndisks < 2)
		return;

	/* The disk list on the right, or "disk N of M" if it is too long. */
	list[0] = '\0';
	for (i = 0; i < t->ndisks; i++) {
		snprintf(one, sizeof(one), " %s ", base(t->disks[i].name));
		strlcat(list, one, sizeof(list));
	}
	len = (int)strlen(list);
	if (len + 1 > COLS - (int)strlen(left) - 2) {
		snprintf(list, sizeof(list), "disk %d of %d ", t->cur + 1,
		    t->ndisks);
		put(0, COLS - (int)strlen(list), (int)strlen(list), list);
		return;
	}
	x = COLS - len - 1;
	for (i = 0; i < t->ndisks; i++) {
		snprintf(one, sizeof(one), " %s ", base(t->disks[i].name));
		if (i == t->cur)
			attron(sel_attr(t));
		put(0, x, (int)strlen(one), one);
		if (i == t->cur)
			attroff(sel_attr(t));
		x += (int)strlen(one);
	}
}

static void
draw_bar(const struct tui *t)
{
	const struct dt_disk *d = view(t);
	const struct dt_row *r;
	struct dt_seg segs[DT_MAXROW];
	char text[128], flag[64];
	attr_t a;
	int i, x, n, w = COLS - 2, alt = 0, bad, isfree;

	move(1, 0);
	addch(ACS_ULCORNER);
	for (x = 0; x < w; x++)
		addch(ACS_HLINE);
	addch(ACS_URCORNER);
	move(2, 0);
	addch(ACS_VLINE);
	for (x = 0; x < w; x++)
		addch(' ');
	addch(ACS_VLINE);
	move(3, 0);
	addch(ACS_LLCORNER);
	for (x = 0; x < w; x++)
		addch(ACS_HLINE);
	addch(ACS_LRCORNER);

	n = dt_view_bar(d, t->rows, t->nrows, w, segs, DT_MAXROW);
	for (i = 0; i < n; i++) {
		r = &t->rows[segs[i].row];
		isfree = r->kind == DT_ROW_OFREE || r->kind == DT_ROW_LFREE;
		dt_row_flag(d, r, flag, sizeof(flag), &bad);
		if (dt_bar_marked(d, t->rows, t->sel[t->cur], segs[i].row))
			a = sel_attr(t);
		else if (isfree)
			a = A_NORMAL;
		else if (t->colours)
			a = COLOR_PAIR(bad ? P_SEGBAD : alt ? P_SEGB : P_SEGA);
		else
			a = bad ? A_BOLD : A_NORMAL;
		if (!isfree)
			alt = !alt;
		attron(a);
		move(2, 1 + segs[i].x0);
		for (x = segs[i].x0; x < segs[i].x1; x++)
			addch(' ');
		/* A line at the start of each segment, but not at the edge. */
		if (segs[i].x0 > 0)
			mvaddch(2, 1 + segs[i].x0, ACS_VLINE);
		if (!isfree && segs[i].x1 - segs[i].x0 > 1) {
			dt_seg_text(d, r, text, sizeof(text));
			mvaddnstr(2, 2 + segs[i].x0, text,
			    segs[i].x1 - segs[i].x0 - 1);
		}
		attroff(a);
	}
}

/* Column widths for this terminal width. */
struct cols {
	int name, type, fs, mount, size, notes;
};

static void
widths(struct cols *c)
{
	int extra = COLS - MINCOLS;

	c->name = 7;
	c->type = 13;
	c->fs = 5;
	c->mount = 10;
	c->size = 7;
	if (extra > 0) {
		c->type += extra / 4 > 10 ? 10 : extra / 4;
		c->mount += extra / 4;
	}
	/* " name type fs mount size used free  notes" */
	c->notes = COLS - (1 + c->name + 1 + c->type + 1 + c->fs + 1 +
	    c->mount + 1 + 3 * (c->size + 1) + 1);
}

/* Under the table: the queue line, the status line and the keys. */
static int
table_height(void)
{
	return LINES - TABLE_Y - 3;
}

static void
draw_row(const struct tui *t, int y, int i, const struct cols *c)
{
	const struct dt_disk *d = view(t);
	const struct dt_row *r = &t->rows[i];
	const struct dt_fs *fs = dt_row_fs(d, r);
	char name[32], type[64], size[16], used[16], fr[16], flag[64];
	char line[1024];
	const char *mount = "";
	int bad, sel = i == t->sel[t->cur], len;

	dt_row_name(d, r, name, sizeof(name));
	dt_row_type(d, r, type, sizeof(type));
	dt_human(r->size * d->secsize, size, sizeof(size));
	used[0] = fr[0] = '\0';
	if (fs != NULL && fs->have_space) {
		dt_human(fs->size - fs->free, used, sizeof(used));
		dt_human(fs->free, fr, sizeof(fr));
	}
	if (r->kind == DT_ROW_PART)
		mount = d->part[r->index].mount;
	snprintf(line, sizeof(line), " %-*.*s %-*.*s %-*.*s %-*.*s %*s %*s %*s ",
	    c->name, c->name, name, c->type, c->type, type, c->fs, c->fs,
	    fs != NULL ? dt_fs_name(fs->kind) : "", c->mount, c->mount, mount,
	    c->size, size, c->size, used, c->size, fr);
	len = (int)strlen(line);
	/* The room of the Notes column: a long note picks a short form */
	dt_row_flag(d, r, flag, COLS - len + 1 < (int)sizeof(flag) ?
	    (size_t)(COLS - len + 1) : sizeof(flag), &bad);
	if (sel)
		attron(sel_attr(t));
	put(y, 0, len, line);
	if (!sel && bad)
		attron(bad_attr(t));
	put(y, len, COLS - len, flag);
	if (!sel && bad)
		attroff(bad_attr(t));
	if (sel)
		attroff(sel_attr(t));
}

static void
draw_table(struct tui *t)
{
	struct cols c;
	char head[512];
	int h = table_height(), i, *top = &t->top[t->cur];
	int sel = t->sel[t->cur];

	widths(&c);
	snprintf(head, sizeof(head), " %-*s %-*s %-*s %-*s %*s %*s %*s %s",
	    c.name, "Part", c.type, "Type", c.fs, "FS", c.mount, "Mount",
	    c.size, "Size", c.size, "Used", c.size, "Free", "Notes");
	attron(A_BOLD);
	put(4, 0, COLS, head);
	attroff(A_BOLD);

	if (sel < *top)
		*top = sel;
	if (sel >= *top + h)
		*top = sel - h + 1;
	if (*top > t->nrows - h)
		*top = t->nrows - h;
	if (*top < 0)
		*top = 0;
	for (i = 0; i < h; i++) {
		if (*top + i < t->nrows)
			draw_row(t, TABLE_Y + i, *top + i, &c);
		else {
			move(TABLE_Y + i, 0);
			clrtoeol();
		}
	}
	if (*top > 0)
		mvaddch(TABLE_Y, COLS - 1, ACS_UARROW);
	if (*top + h < t->nrows)
		mvaddch(TABLE_Y + h - 1, COLS - 1, ACS_DARROW);
}

static void
draw_status(const struct tui *t)
{
	const struct dt_disk *d = view(t);
	const struct dt_row *r = &t->rows[t->sel[t->cur]];
	char name[32], notes[600], line[700], flag[64], *s;
	int bad;

	dt_row_name(d, r, name, sizeof(name));
	for (s = name; *s == ' '; s++)
		;
	dt_row_notes(d, r, notes, sizeof(notes));
	dt_row_flag(d, r, flag, sizeof(flag), &bad);
	if (t->msg[0] != '\0') {
		snprintf(line, sizeof(line), " %s", t->msg);
		bad = t->msgbad;
	} else if (t->disks[t->cur].unplugged) {
		snprintf(line, sizeof(line), " %s is unplugged. The screen "
		    "shows it as it was; its queue waits for the disk",
		    base(t->disks[t->cur].name));
		bad = 1;
	} else if (t->disks[t->cur].unread[0] != '\0') {
		snprintf(line, sizeof(line), " %s cannot be read (%s); this is "
		    "how it was", base(t->disks[t->cur].name),
		    t->disks[t->cur].unread);
		bad = 1;
	} else if (notes[0] != '\0')
		snprintf(line, sizeof(line), " %s: %s", s, notes);
	else
		line[0] = '\0';
	if (bad)
		attron(bad_attr(t));
	put(LINES - 2, 0, COLS, line);
	if (bad)
		attroff(bad_attr(t));
}

/* The queue of this disk, and what the screen shows. */
static void
draw_queue(const struct tui *t)
{
	const struct dt_queue *q = &t->q[t->cur];
	char line[1024], right[64];
	int i, w;

	if (q->n == 0)
		snprintf(line, sizeof(line), "%s", " queue: empty");
	else {
		snprintf(line, sizeof(line), " queue (%d):", q->n);
		for (i = 0; i < q->n; i++) {
			strlcat(line, i == 0 ? " " : "; ", sizeof(line));
			strlcat(line, q->op[i].text, sizeof(line));
		}
	}
	snprintf(right, sizeof(right), " %s ", t->now ? "the disk now (p: "
	    "preview)" : "preview");
	w = COLS - (int)strlen(right);
	if ((int)strlen(line) > w - 1 && w > 4) {
		line[w - 4] = '\0';
		strlcat(line, "...", sizeof(line));
	}
	put(LINES - 3, 0, w, line);
	attron(t->now ? bad_attr(t) : A_BOLD);
	put(LINES - 3, w, (int)strlen(right), right);
	attroff(t->now ? bad_attr(t) : A_BOLD);
}

static void
key(int y, int *x, const char *k, const char *what)
{
	attron(A_BOLD);
	mvaddstr(y, *x, k);
	attroff(A_BOLD);
	addstr(" ");
	addstr(what);
	addstr("  ");
	getyx(stdscr, y, *x);
}

static void
draw_keys(void)
{
	int x = 1, y = LINES - 1;

	move(y, 0);
	clrtoeol();
	key(y, &x, "n", "new");
	key(y, &x, "d", "delete");
	key(y, &x, "f", "format");
	key(y, &x, "r", "resize");
	key(y, &x, "t", "type");
	key(y, &x, "u", "undo");
	key(y, &x, "a", "apply");
	key(y, &x, "?", "help");
	key(y, &x, "q", "quit");
}

static int
too_small(void)
{
	char msg[128];

	if (COLS >= MINCOLS && LINES >= MINLINES)
		return 0;
	erase();
	snprintf(msg, sizeof(msg), "disktool needs %d x %d at least; this "
	    "terminal is %d x %d.", MINCOLS, MINLINES, COLS, LINES);
	mvaddnstr(LINES / 2 - 1, 0, msg, COLS);
	mvaddnstr(LINES / 2 + 1, 0, "Make it larger, or press q to quit.",
	    COLS);
	refresh();
	return 1;
}

static void
draw(struct tui *t)
{
	if (too_small())
		return;
	erase();
	draw_title(t);
	draw_bar(t);
	draw_table(t);
	draw_queue(t);
	draw_status(t);
	draw_keys();
	move(LINES - 1, COLS - 1);
	refresh();
}

/* The dialogue: lines wrapped to the box, scrolled with the arrow keys. */

#define MAXWRAP	1024

static int
wrap(char (*in)[DT_INFOLEN], int nin, int w, char (*out)[DT_INFOLEN],
    int max)
{
	const char *s, *e, *brk;
	int i, n = 0, indent, lead;

	for (i = 0; i < nin && n < max; i++) {
		s = in[i];
		indent = 0;
		lead = (int)strspn(s, " ") + 2;
		if (lead > w / 2)
			lead = 2;
		do {
			int room = w - indent;

			if ((int)strlen(s) <= room) {
				snprintf(out[n++], DT_INFOLEN, "%*s%s", indent,
				    "", s);
				break;
			}
			brk = NULL;
			for (e = s; e < s + room; e++)
				if (*e == ' ')
					brk = e;
			if (brk == NULL)
				brk = s + room;
			snprintf(out[n++], DT_INFOLEN, "%*s%.*s", indent, "",
			    (int)(brk - s), s);
			s = *brk == ' ' ? brk + 1 : brk;
			indent = lead;
		} while (*s != '\0' && n < max);
	}
	return n;
}

/*
 * Shows lines in a box. With yes set, y closes the box and returns 1; the
 * footer shows "y: " and yes.
 */
static int
dialogue(struct tui *t, const char *title, char (*in)[DT_INFOLEN], int nin,
    const char *yes)
{
	static char lines[MAXWRAP][DT_INFOLEN];
	char head[128];
	int ch, i, j, n = 0, w, h, y0, x0, top = 0, body = 1, longest = 0;

	for (;;) {
		draw(t);
		if (too_small())
			goto key;
		for (i = 0; i < nin; i++)
			if ((int)strlen(in[i]) > longest)
				longest = (int)strlen(in[i]);
		w = longest + 4;
		if (w < 40)
			w = 40;
		if (w > COLS - 4)
			w = COLS - 4;
		if (w > 100)
			w = 100;
		n = wrap(in, nin, w - 4, lines, MAXWRAP);
		h = n + 4;
		if (h > LINES - 2)
			h = LINES - 2;
		body = h - 4;
		if (top > n - body)
			top = n - body;
		if (top < 0)
			top = 0;
		y0 = (LINES - h) / 2;
		x0 = (COLS - w) / 2;

		for (i = 0; i < h; i++) {
			move(y0 + i, x0);
			for (j = 0; j < w; j++)
				addch(' ');
		}
		mvaddch(y0, x0, ACS_ULCORNER);
		mvaddch(y0, x0 + w - 1, ACS_URCORNER);
		mvaddch(y0 + h - 1, x0, ACS_LLCORNER);
		mvaddch(y0 + h - 1, x0 + w - 1, ACS_LRCORNER);
		for (i = 1; i < w - 1; i++) {
			mvaddch(y0, x0 + i, ACS_HLINE);
			mvaddch(y0 + h - 1, x0 + i, ACS_HLINE);
		}
		for (i = 1; i < h - 1; i++) {
			mvaddch(y0 + i, x0, ACS_VLINE);
			mvaddch(y0 + i, x0 + w - 1, ACS_VLINE);
		}
		snprintf(head, sizeof(head), " %s ", title);
		attron(A_BOLD);
		mvaddnstr(y0, x0 + 2, head, w - 4);
		attroff(A_BOLD);
		for (i = 0; i < body && top + i < n; i++)
			mvaddnstr(y0 + 2 + i, x0 + 2, lines[top + i], w - 4);
		snprintf(head, sizeof(head), " %s%s%s%sq: close ",
		    n > body ? "up/down: scroll   " : "",
		    yes != NULL ? "y: " : "", yes != NULL ? yes : "",
		    yes != NULL ? "   " : "");
		mvaddnstr(y0 + h - 1, x0 + w - 2 - (int)strlen(head), head,
		    (int)strlen(head));
		if (top > 0)
			mvaddch(y0 + 1, x0 + w - 2, ACS_UARROW);
		if (top + body < n)
			mvaddch(y0 + h - 2, x0 + w - 2, ACS_DARROW);
		move(LINES - 1, COLS - 1);
		refresh();
key:
		switch (ch = getch()) {
		case KEY_UP: case 'k':
			top--;
			break;
		case KEY_DOWN: case 'j':
			top++;
			break;
		case KEY_PPAGE:
			top -= body > 1 ? body - 1 : 1;
			break;
		case KEY_NPAGE: case ' ':
			top += body > 1 ? body - 1 : 1;
			break;
		case KEY_HOME:
			top = 0;
			break;
		case KEY_END:
			top = n;
			break;
		case 'y':
			if (yes != NULL)
				return 1;
			break;
		case 'q': case KEY_ESC: case '\n': case '\r': case KEY_ENTER:
		case 'i': case '?':
			return 0;
		default:
			break;
		}
	}
}

static void
info(struct tui *t)
{
	static char lines[DT_MAXINFO][DT_INFOLEN];
	char title[128];
	int n;

	n = dt_view_info(view(t), &t->rows[t->sel[t->cur]], title,
	    sizeof(title), lines, DT_MAXINFO);
	dialogue(t, title, lines, n, NULL);
}

static const char *help_text[] = {
	"disktool " DT_VERSION " shows the partitions of the disks, and "
	    "makes a queue of changes. Apply shows the steps of the queue; y "
	    "in that box runs them, after you type the name of the disk. A * "
	    "after an MBR entry marks the active entry: the MBR boot code "
	    "starts it.",
	"",
	"up, down, k, j: select a row",
	"page up, page down, home, end: move by more rows",
	"tab, right, l: the next disk; shift-tab, left, h: the disk before",
	"enter, i: all that disktool knows about the selected row; on the "
	    "disk row, the warnings",
	"",
	"n: a new partition in the selected free space; on a blank disk, or "
	    "on the disk row of an MBR or GPT with no entries: a new disk in "
	    "one step. It asks first: data (one FFS partition) or boot (EFI "
	    "system partition, the automatic layout, installboot)",
	"d: delete the selected partition; on the disk row, delete a table "
	    "with no entries",
	"r: resize the selected partition (its start stays); on the disk "
	    "row: use the space at the end of a disk that has grown",
	"v: move the selected partition, with its data (its size stays); "
	    "the OpenBSD partition moves with its disklabel and letters",
	"y: copy the selected partition, with its data, to free space of "
	    "this disk or of another one",
	"f: format: a new filesystem",
	"c: check the filesystem, and repair it if you ask",
	"e: a new label for a FAT or ext2 filesystem, with no format, and a "
	    "new UUID or volume ID",
	"t: type and flags; on the disk row: a new DUID",
	"L: find lost partitions: filesystems, a disklabel or a GPT that no "
	    "entry holds, in the free space or on the whole disk. It only "
	    "reads. Enter on a find puts recover in the queue: an entry or a "
	    "letter at its place, with no format",
	"m: mount point (for /etc/fstab)",
	"o: mount or unmount now; on swap, swap on or off. Only when the "
	    "queue of the disk is empty",
	"s: softraid: on a partition of fstype RAID, a new RAID 1 or CRYPTO "
	    "volume; on a chunk that is not attached, attach its volume; on "
	    "one that is, detach it. A volume is a disk of its own",
	"u: undo the last change in the queue",
	"p: the preview (after the queue), or the disk as it is now",
	"w: save the queue in a file, for disktool apply",
	"a: apply: the steps of the queue; y runs them",
	"ctrl-r: read the disks again; each queue is checked again, and an "
	    "operation that no longer fits goes, with the ones after it, "
	    "when you say yes",
	"A disk that you plug in gets its own tab, and a box tells you. "
	    "Nothing is written to it. A disk that you unplug keeps its "
	    "tab while its queue is not empty",
	"ctrl-l: draw the screen again",
	"?: this help",
	"q: quit",
	"",
	"The bar shows the whole disk from start to end. Free space is "
	    "blank. The selected row is marked in the bar too.",
	"The table shows the MBR or GPT entries in disk order, with the "
	    "disklabel partitions under the OpenBSD partition. The Notes "
	    "column shows the most important note; the line under the "
	    "table shows all of them.",
	"Changes go in the queue of each disk, and the screen shows the "
	    "disk as it will be after the queue. Nothing in use (mounted, "
	    "swap, softraid) and nothing on top of data in use can be "
	    "deleted, formatted, given a new type, resized or checked.",
	"In a form: up and down choose the field, left and right change a "
	    "choice, enter puts the change in the queue, escape cancels.",
};

static void
help(struct tui *t)
{
	static char lines[sizeof(help_text) / sizeof(help_text[0])][DT_INFOLEN];
	int i, n = (int)(sizeof(help_text) / sizeof(help_text[0]));

	for (i = 0; i < n; i++)
		dt_strlcpy(lines[i], help_text[i], DT_INFOLEN);
	dialogue(t, "help", lines, n, NULL);
}

static void
next_disk(struct tui *t, int step)
{
	if (t->ndisks < 2)
		return;
	t->cur = (t->cur + step + t->ndisks) % t->ndisks;
	load_rows(t);
}

/* Boxes and forms. */

static void
draw_box(int y0, int x0, int h, int w, const char *title)
{
	char head[128];
	int i, j;

	for (i = 0; i < h; i++) {
		move(y0 + i, x0);
		for (j = 0; j < w; j++)
			addch(' ');
	}
	mvaddch(y0, x0, ACS_ULCORNER);
	mvaddch(y0, x0 + w - 1, ACS_URCORNER);
	mvaddch(y0 + h - 1, x0, ACS_LLCORNER);
	mvaddch(y0 + h - 1, x0 + w - 1, ACS_LRCORNER);
	for (i = 1; i < w - 1; i++) {
		mvaddch(y0, x0 + i, ACS_HLINE);
		mvaddch(y0 + h - 1, x0 + i, ACS_HLINE);
	}
	for (i = 1; i < h - 1; i++) {
		mvaddch(y0 + i, x0, ACS_VLINE);
		mvaddch(y0 + i, x0 + w - 1, ACS_VLINE);
	}
	snprintf(head, sizeof(head), " %s ", title);
	attron(A_BOLD);
	mvaddnstr(y0, x0 + 2, head, w - 4);
	attroff(A_BOLD);
}

/* Asks a yes or no question. */
static int
ask(struct tui *t, const char *title, const char *question)
{
	static char in[1][DT_INFOLEN], lines[8][DT_INFOLEN];
	int ch, i, n, w, h, y0, x0;

	dt_strlcpy(in[0], question, DT_INFOLEN);
	for (;;) {
		draw(t);
		if (!too_small()) {
			w = COLS - 4 < 64 ? COLS - 4 : 64;
			n = wrap(in, 1, w - 4, lines, 8);
			h = n + 4;
			y0 = (LINES - h) / 2;
			x0 = (COLS - w) / 2;
			draw_box(y0, x0, h, w, title);
			for (i = 0; i < n; i++)
				mvaddnstr(y0 + 2 + i, x0 + 2, lines[i], w - 4);
			mvaddstr(y0 + h - 1, x0 + w - 18, " y: yes   n: no ");
			move(LINES - 1, COLS - 1);
			refresh();
		}
		ch = getch();
		if (ch == 'y' || ch == 'Y')
			return 1;
		if (ch == 'n' || ch == 'N' || ch == KEY_ESC || ch == 'q')
			return 0;
	}
}

/*
 * A question with its own answers: keys holds the key of each, in lower
 * case, and hint shows them. There is no default: enter does nothing.
 * Returns the key, or 0 for esc and q.
 */
static int
choose(struct tui *t, const char *title, const char *question,
    const char *hint, const char *keys)
{
	static char in[1][DT_INFOLEN], lines[8][DT_INFOLEN];
	int ch, i, n, w, h, y0, x0;

	dt_strlcpy(in[0], question, DT_INFOLEN);
	for (;;) {
		draw(t);
		if (!too_small()) {
			w = COLS - 4 < 64 ? COLS - 4 : 64;
			n = wrap(in, 1, w - 4, lines, 8);
			h = n + 4;
			y0 = (LINES - h) / 2;
			x0 = (COLS - w) / 2;
			draw_box(y0, x0, h, w, title);
			for (i = 0; i < n; i++)
				mvaddnstr(y0 + 2 + i, x0 + 2, lines[i], w - 4);
			mvaddstr(y0 + h - 1, x0 + w - 2 - (int)strlen(hint),
			    hint);
			move(LINES - 1, COLS - 1);
			refresh();
		}
		ch = getch();
		if (ch == KEY_ESC || ch == 'q')
			return 0;
		if (ch >= 'A' && ch <= 'Z')
			ch = ch - 'A' + 'a';
		if (ch > 0 && ch < 128 && strchr(keys, ch) != NULL)
			return ch;
	}
}

enum { F_TEXT, F_CHOICE };
#define MAXCHOICE	130

struct field {
	const char	*label;
	int		 kind;
	char		 val[96];
	const char	*choice[MAXCHOICE];
	int		 nchoice;
	int		 cur;
};

static void
field_text(struct field *f, const char *label, const char *def)
{
	memset(f, 0, sizeof(*f));
	f->label = label;
	f->kind = F_TEXT;
	dt_strlcpy(f->val, def, sizeof(f->val));
}

static void
field_choice(struct field *f, const char *label, const char *const *list,
    int n, const char *def)
{
	int i;

	memset(f, 0, sizeof(*f));
	f->label = label;
	f->kind = F_CHOICE;
	for (i = 0; i < n && i < MAXCHOICE; i++) {
		f->choice[i] = list[i];
		if (def != NULL && strcmp(list[i], def) == 0)
			f->cur = i;
	}
	f->nchoice = i;
}

static const char *
fval(const struct field *f)
{
	return f->kind == F_CHOICE ? f->choice[f->cur] : f->val;
}

/*
 * A form: one line for each field. Returns 1 when the user presses enter,
 * 0 for escape. err, when not NULL, is shown under the fields.
 */
static int
form(struct tui *t, const char *title, const char *about, struct field *f,
    int n, const char *err)
{
	static char in[2][DT_INFOLEN], al[4][DT_INFOLEN], el[3][DT_INFOLEN];
	char buf[160], hint[80];
	size_t len;
	int at, ch, i, k, w, h, y, y0, x0, na, ne;

	/* After an error the form opens on the field of the last enter. */
	at = err != NULL && t->field < n ? t->field : 0;
	dt_strlcpy(in[0], about != NULL ? about : "", DT_INFOLEN);
	dt_strlcpy(in[1], err != NULL ? err : "", DT_INFOLEN);
	for (;;) {
		draw(t);
		if (!too_small()) {
			w = COLS - 4 < 70 ? COLS - 4 : 70;
			na = about != NULL ? wrap(in, 1, w - 4, al, 4) : 0;
			ne = err != NULL ? wrap(in + 1, 1, w - 4, el, 3) : 0;
			h = n + 6 + (na > 0 ? na + 1 : 0) +
			    (ne > 0 ? ne + 1 : 0);
			y0 = (LINES - h) / 2;
			x0 = (COLS - w) / 2;
			draw_box(y0, x0, h, w, title);
			y = y0 + 2;
			for (i = 0; i < na; i++)
				mvaddnstr(y++, x0 + 2, al[i], w - 4);
			if (na > 0)
				y++;
			for (i = 0; i < n; i++, y++) {
				if (f[i].kind == F_CHOICE)
					snprintf(buf, sizeof(buf), "%13s: < %s >",
					    f[i].label, fval(&f[i]));
				else
					snprintf(buf, sizeof(buf), "%13s: %s%s",
					    f[i].label, f[i].val, i == at ? "_" :
					    "");
				if (i == at)
					attron(sel_attr(t));
				put(y, x0 + 2, w - 4, buf);
				if (i == at)
					attroff(sel_attr(t));
			}
			if (ne > 0) {
				attron(bad_attr(t));
				for (i = 0; i < ne; i++)
					mvaddnstr(y + 1 + i, x0 + 2, el[i],
					    w - 4);
				attroff(bad_attr(t));
				y += ne + 1;
			}
			hint[0] = '\0';
			if (n > 1)
				strlcat(hint, "up/down: field   ", sizeof(hint));
			for (i = 0; i < n && f[i].kind != F_CHOICE; i++)
				;
			if (i < n)
				strlcat(hint, "left/right: choice   ",
				    sizeof(hint));
			for (i = 0; i < n && f[i].kind != F_TEXT; i++)
				;
			if (i < n)
				strlcat(hint, "type: text", sizeof(hint));
			mvaddnstr(y + 1, x0 + 2, hint, w - 4);
			snprintf(buf, sizeof(buf), " enter: %s   esc: cancel ",
			    t->ok != NULL ? t->ok : "queue it");
			mvaddstr(y0 + h - 1, x0 + w - 2 - (int)strlen(buf), buf);
			move(LINES - 1, COLS - 1);
			refresh();
		}
		ch = getch();
		switch (ch) {
		case KEY_UP: case KEY_BTAB:
			at = (at + n - 1) % n;
			break;
		case KEY_DOWN: case '\t':
			at = (at + 1) % n;
			break;
		case KEY_LEFT:
			if (f[at].kind == F_CHOICE)
				f[at].cur = (f[at].cur + f[at].nchoice - 1) %
				    f[at].nchoice;
			break;
		case KEY_RIGHT:
			if (f[at].kind == F_CHOICE)
				f[at].cur = (f[at].cur + 1) % f[at].nchoice;
			break;
		case '\n': case '\r': case KEY_ENTER:
			t->field = at;
			return 1;
		case KEY_ESC:
			return 0;
		case KEY_BACKSPACE: case 127: case 8:
			len = strlen(f[at].val);
			if (f[at].kind == F_TEXT && len > 0)
				f[at].val[len - 1] = '\0';
			break;
		case CTRL('u'):
			if (f[at].kind == F_TEXT)
				f[at].val[0] = '\0';
			break;
		default:
			if (ch < 0x20 || ch > 0x7e)
				break;
			if (f[at].kind == F_TEXT) {
				len = strlen(f[at].val);
				if (len + 1 < sizeof(f[at].val)) {
					f[at].val[len] = (char)ch;
					f[at].val[len + 1] = '\0';
				}
			} else
				/* A key jumps to the next choice it starts. */
				for (k = 1; k <= f[at].nchoice; k++) {
					i = (f[at].cur + k) % f[at].nchoice;
					if (f[at].choice[i][0] == ch) {
						f[at].cur = i;
						break;
					}
				}
			break;
		}
	}
}

/* The queue. */

/* Adds " key=value", with quotes when the value has blanks. */
static void
arg(char *line, size_t size, const char *key, const char *val)
{
	char buf[160];

	snprintf(buf, sizeof(buf), strchr(val, ' ') != NULL ? " %s=\"%s\"" :
	    " %s=%s", key, val);
	strlcat(line, buf, size);
}

/* Selects the row of part[] or outer[] index i, after a change. */
static void
select_row(struct tui *t, int kind, int index)
{
	int i;

	for (i = 0; i < t->nrows; i++)
		if (t->rows[i].kind == kind && t->rows[i].index == index) {
			t->sel[t->cur] = i;
			return;
		}
}

/*
 * The source of a copy from another disk: that disk as read, when its
 * queue is empty (the copy reads the disk as it is).
 */
static int
find_disk(void *arg, const char *name, const struct dt_disk **out,
    char *err, size_t esize)
{
	struct tui *t = arg;
	int i;

	for (i = 0; i < t->ndisks; i++)
		if (strcmp(t->disks[i].name, name) == 0) {
			if (t->q[i].n > 0) {
				snprintf(err, esize, "%s", "its queue is not "
				    "empty: apply it first, as a copy reads the "
				    "disk as it is now");
				return -1;
			}
			*out = &t->disks[i];
			return 0;
		}
	snprintf(err, esize, "%s", "it is not on the screen");
	return -1;
}

static void
queue_reset(struct tui *t, int k)
{
	dt_queue_init(&t->q[k], &t->disks[k]);
	t->q[k].find = find_disk;
	t->q[k].find_arg = t;
}

/*
 * Adds line to the queue of disk k, which the screen then shows, with the
 * new, copied or moved partition selected.
 */
static int
queue_on(struct tui *t, int k, const char *line, char *err, size_t esize)
{
	struct dt_queue *q = &t->q[k];
	const struct dt_op *op;
	int rc, other = k != t->cur;

	if ((rc = dt_queue_add(q, line, &t->pv[k], err, esize)) != 1)
		return -1;
	t->cur = k;
	t->now = 0;
	load_rows(t);
	op = &q->op[q->n - 1];
	if (op->kind == DT_OP_CREATE)
		select_row(t, op->entry >= 0 ? DT_ROW_OUTER : DT_ROW_PART,
		    op->slot);
	else if (op->kind == DT_OP_COPY)
		select_row(t, op->to_letter != 0 ? DT_ROW_PART : DT_ROW_OUTER,
		    op->slot);
	else if (op->kind == DT_OP_MOVE)
		select_row(t, op->letter != 0 ? DT_ROW_PART : DT_ROW_OUTER,
		    op->slot);
	message(t, 0, "queued%s%s: %s", other ? " for " : "", other ?
	    base(t->disks[k].name) : "", op->text);
	return 0;
}

static int
queue_line(struct tui *t, const char *line, char *err, size_t esize)
{
	return queue_on(t, t->cur, line, err, esize);
}

static void
undo(struct tui *t)
{
	struct dt_queue *q = &t->q[t->cur];

	if (q->n == 0) {
		message(t, 1, "%s", "the queue is empty");
		return;
	}
	q->n--;
	dt_queue_preview(q, &t->pv[t->cur]);
	load_rows(t);
	message(t, 0, "undone: %s", q->op[q->n].text);
}

/* Changes are made in the preview. */
static int
editable(struct tui *t)
{
	if (!t->now)
		return 1;
	message(t, 1, "%s", "this is the disk as it is now: press p for the "
	    "preview, where changes are made");
	return 0;
}

static const char *const fs_label[] = {
	"ffs2", "ffs1", "swap", "fat32", "fat16", "ext2", "none"
};
static const char *const fs_format[] = {
	"ffs2", "ffs1", "fat32", "fat16", "ext2"
};
static const char *const fs_outer[] = { "none", "fat32", "fat16", "ext2" };
static const char *const fs_outerfmt[] = { "fat32", "fat16", "ext2" };
static const char *const types[] = {
	"openbsd", "efi", "msdata", "linux", "swap"
};
/* An MBR with no extended entry; a logical entry (Phase 15). */
static const char *const types_ext[] = {
	"openbsd", "efi", "msdata", "linux", "swap", "extended"
};
static const char *const types_logical[] = { "msdata", "linux", "swap" };
static const char *const fstypes[] = {
	"4.2BSD", "swap", "MSDOS", "ext2fs", "RAID", "unused", "other"
};
static const char *const noyes[] = { "no", "yes" };
static const char *const tables[] = { "gpt", "mbr" };
static const char *const letters[] = {
	"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n",
	"o", "p"
};
#define NELEM(a)	((int)(sizeof(a) / sizeof((a)[0])))

/* The name of a row's target in a FILE line: a letter, mbrN or gptN. */
static int
target(const struct tui *t, const struct dt_row *r, char *buf, size_t size)
{
	const struct dt_disk *d = view(t);

	if (r->kind == DT_ROW_PART)
		snprintf(buf, size, "%c", d->part[r->index].letter);
	else if (r->kind == DT_ROW_OUTER)
		snprintf(buf, size, "%s%d", d->table == DT_TAB_GPT ? "gpt" :
		    "mbr", d->outer[r->index].index);
	else
		return -1;
	return 0;
}

static void
about_space(const struct dt_disk *d, uint64_t start, uint64_t len, char *buf,
    size_t size)
{
	char hs[16];

	dt_human(len * d->secsize, hs, sizeof(hs));
	snprintf(buf, size, "free space: sectors %llu to %llu (%s)",
	    (unsigned long long)start, (unsigned long long)(start + len - 1),
	    hs);
}

static uint64_t
aligned(const struct dt_disk *d, uint64_t start, uint64_t end)
{
	uint64_t a = (1024 * 1024) / d->secsize, s;

	if (a == 0)
		a = 1;
	s = (start + a - 1) / a * a;
	return s < end ? s : start;
}

/*
 * The start of a new letter in the free space start..start+len when the
 * form leaves it empty: the first 1M boundary, and for ext2 and FAT, which
 * write in their first sectors, the first one after the disklabel.
 */
static uint64_t
part_start(const struct dt_disk *d, uint64_t start, uint64_t len,
    const char *fs)
{
	uint64_t s = aligned(d, start, start + len), lab;

	if (strcmp(fs, "ext2") != 0 && strncmp(fs, "fat", 3) != 0)
		return s;
	lab = d->haslabel ? d->labelsect : d->obsd >= 0 ?
	    d->outer[d->obsd].start + DOS_LABELSECTOR : DOS_LABELSECTOR;
	if (lab >= s && lab < start + len)
		s = aligned(d, lab + 1, start + len);
	return s;
}

static const char *const disk_layouts[] = { "auto", "one", "none" };

/*
 * A new disk in one step: the lines of a new table, an EFI system
 * partition, the OpenBSD partition, the automatic layout (or one FFS
 * partition) and installboot. They go in the queue together, or none.
 * disktool does not guess what the disk is for: it asks, data or boot,
 * and the answer fills the form, where each field can still change.
 */
static void
new_disk(struct tui *t)
{
	struct dt_queue *q = &t->q[t->cur];
	struct field f[7];
	char lines[6][256], err[256] = "", why[256], about[256];
	int i, n, n0, gpt, efi, layout, boot;

	switch (choose(t, "new disk", "What is the new disk for? Data: one "
	    "FFS partition, with no EFI system partition and no installboot. "
	    "Boot: the installer's layout, an EFI system partition and "
	    "installboot. The next form shows each field, and you can change "
	    "them there.", " d: data   b: boot   esc: cancel ", "db")) {
	case 'd':
		boot = 0;
		break;
	case 'b':
		boot = 1;
		break;
	default:
		return;
	}
	snprintf(about, sizeof(about), "%s", "EFI partition: a size, or "
	    "none. Layout: auto is the installer's (disklabel -A), one is one "
	    "FFS partition a, none is the table only. RAM and fstab file are "
	    "for auto (no RAM: this machine's).");
	field_choice(&f[0], "table", tables, NELEM(tables), "gpt");
	field_text(&f[1], "EFI partition", boot ? "260M" : "none");
	field_choice(&f[2], "layout", disk_layouts, NELEM(disk_layouts),
	    boot ? "auto" : "one");
	field_text(&f[3], "RAM", "");
	field_text(&f[4], "fstab file", "");
	field_text(&f[5], "mount point", "");
	field_choice(&f[6], "installboot", noyes, 2, boot ? "yes" : "no");
	for (;;) {
		if (!form(t, boot ? "new boot disk" : "new data disk", about, f,
		    7, err[0] ? err : NULL))
			return;
		gpt = f[0].cur == 0;
		efi = f[1].val[0] != '\0' && strcmp(f[1].val, "none") != 0;
		layout = f[2].cur;
		/*
		 * The screen unveils /tmp, and the current folder for w with
		 * no read: there the check of Apply cannot see the folder.
		 */
		if (layout == 0 && f[4].val[0] != '\0' &&
		    (strncmp(f[4].val, "/tmp/", 5) != 0 ||
		    f[4].val[5] == '\0')) {
			snprintf(err, sizeof(err), "%s", "fstab file: the screen "
			    "writes it in /tmp only, as /tmp/fstab.new");
			continue;
		}
		n = 0;
		snprintf(lines[n++], sizeof(lines[0]), "init %s", fval(&f[0]));
		if (efi) {
			snprintf(lines[n], sizeof(lines[0]), "create %s",
			    gpt ? "gpt0" : "mbr0");
			arg(lines[n], sizeof(lines[0]), "size", f[1].val);
			arg(lines[n], sizeof(lines[0]), "type", "efi");
			arg(lines[n++], sizeof(lines[0]), "fs", "fat32");
		}
		/*
		 * active= only to boot: the MBR boot code starts the active
		 * entry, and installboot on an MBR needs it.
		 */
		if (layout != 2) {
			if (gpt)
				snprintf(lines[n++], sizeof(lines[0]), "create "
				    "gpt%d size=rest type=openbsd", efi ? 1 : 0);
			else
				snprintf(lines[n++], sizeof(lines[0]), "create mbr3 "
				    "size=rest type=openbsd%s", f[6].cur == 1 ?
				    " active=yes" : "");
		}
		if (layout == 0) {
			snprintf(lines[n], sizeof(lines[0]), "auto");
			if (f[3].val[0] != '\0')
				arg(lines[n], sizeof(lines[0]), "ram", f[3].val);
			if (f[4].val[0] != '\0')
				arg(lines[n], sizeof(lines[0]), "fstab", f[4].val);
			n++;
		} else if (layout == 1) {
			snprintf(lines[n], sizeof(lines[0]), "create a size=rest "
			    "fs=ffs2");
			if (f[5].val[0] != '\0')
				arg(lines[n], sizeof(lines[0]), "mount", f[5].val);
			n++;
		}
		if (f[6].cur == 1)
			snprintf(lines[n++], sizeof(lines[0]), "installboot");
		n0 = q->n;
		for (i = 0; i < n; i++)
			if (dt_queue_add(q, lines[i], &t->pv[t->cur], why,
			    sizeof(why)) != 1)
				break;
		if (i == n) {
			t->now = 0;
			load_rows(t);
			message(t, 0, "queued %d operation%s: a new disk", n,
			    n == 1 ? "" : "s");
			return;
		}
		/* None of them: the queue and the preview as they were. */
		snprintf(err, sizeof(err), "%s: %s", lines[i], why);
		q->n = n0;
		dt_queue_preview(q, &t->pv[t->cur]);
	}
}

static void
new_part(struct tui *t, uint64_t start, uint64_t len)
{
	const struct dt_disk *d = view(t);
	const char *avail[DT_MAXPART];
	struct field f[6];
	char line[512], err[256] = "", about[200], at[32];
	size_t k;
	int i, n = 0;

	for (i = 0; i < DT_MAXPART; i++)
		if (i != 'c' - 'a' && (!d->haslabel || i >= d->npart ||
		    d->part[i].letter == 0))
			avail[n++] = letters[i];
	if (n == 0) {
		message(t, 1, "%s", "the disklabel has no free letter");
		return;
	}
	about_space(d, start, len, about, sizeof(about));
	k = strlen(about);
	snprintf(about + k, sizeof(about) - k, "%s", ". Start: empty for the "
	    "first 1M boundary; for ext2 and FAT, the first one after the "
	    "disklabel.");
	field_choice(&f[0], "letter", avail, n, NULL);
	field_text(&f[1], "size", "rest");
	field_text(&f[2], "start sector", "");
	field_choice(&f[3], "filesystem", fs_label, NELEM(fs_label), "ffs2");
	field_text(&f[4], "mount point", "");
	field_text(&f[5], "label", "");
	for (;;) {
		if (!form(t, "new disklabel partition", about, f, 6,
		    err[0] ? err : NULL))
			return;
		snprintf(line, sizeof(line), "create %s", fval(&f[0]));
		arg(line, sizeof(line), "size", fval(&f[1]));
		if (f[2].val[0] != '\0')
			arg(line, sizeof(line), "at", fval(&f[2]));
		else {
			snprintf(at, sizeof(at), "%llu", (unsigned long long)
			    part_start(d, start, len, fval(&f[3])));
			arg(line, sizeof(line), "at", at);
		}
		arg(line, sizeof(line), "fs", fval(&f[3]));
		if (f[4].val[0] != '\0')
			arg(line, sizeof(line), "mount", fval(&f[4]));
		if (f[5].val[0] != '\0')
			arg(line, sizeof(line), "label", fval(&f[5]));
		if (queue_line(t, line, err, sizeof(err)) == 0)
			return;
	}
}

static void
new_entry(struct tui *t, uint64_t start, uint64_t len, int logical)
{
	static char names[128][8];
	const struct dt_disk *d = view(t);
	const char *avail[128];
	struct field f[7];
	char line[512], err[256] = "", about[128], at[32];
	uint64_t from = start;
	int i, k, n = 0, gpt = d->table == DT_TAB_GPT;

	/* A logical entry: its number follows the order of the disk. */
	for (i = 4, k = 0; logical && k < d->nouter; k++)
		if (dt_logical(d, k) && d->outer[k].start < start) {
			i++;
			from = start + 1;	/* its extended boot record */
		}
	if (logical) {
		snprintf(names[0], sizeof(names[0]), "mbr%d", i);
		avail[n++] = names[0];
	}
	for (i = 0; !logical && i < (gpt ? 128 : 4); i++) {
		for (k = 0; k < d->nouter; k++)
			if (d->outer[k].index == i)
				break;
		if (k < d->nouter)
			continue;
		snprintf(names[i], sizeof(names[i]), "%s%d", gpt ? "gpt" :
		    "mbr", i);
		avail[n++] = names[i];
	}
	if (n == 0) {
		message(t, 1, "the %s has no free entry", gpt ? "GPT" : "MBR");
		return;
	}
	about_space(d, start, len, about, sizeof(about));
	snprintf(at, sizeof(at), "%llu",
	    (unsigned long long)aligned(d, from, start + len));
	field_choice(&f[0], "entry", avail, n, NULL);
	field_text(&f[1], "size", "rest");
	field_text(&f[2], "start sector", at);
	if (logical)
		field_choice(&f[3], "type", types_logical,
		    NELEM(types_logical), "msdata");
	else if (!gpt && dt_ext_slot(d) == -1)
		field_choice(&f[3], "type", types_ext, NELEM(types_ext),
		    d->obsd < 0 ? "openbsd" : "msdata");
	else
		field_choice(&f[3], "type", types, NELEM(types), d->obsd < 0 ?
		    "openbsd" : "msdata");
	field_choice(&f[4], "filesystem", fs_outer, NELEM(fs_outer), "none");
	if (gpt) {
		field_text(&f[5], "name", "");
		field_choice(&f[6], "bootable", noyes, 2, "no");
	} else {
		field_choice(&f[5], "active", noyes, 2, "no");
		field_text(&f[6], "label", "");
	}
	for (;;) {
		if (!form(t, gpt ? "new GPT entry" : logical ? "new logical "
		    "entry" : "new MBR entry", about, f, 7, err[0] ? err : NULL))
			return;
		snprintf(line, sizeof(line), "create %s", fval(&f[0]));
		arg(line, sizeof(line), "size", fval(&f[1]));
		if (f[2].val[0] != '\0')
			arg(line, sizeof(line), "at", fval(&f[2]));
		arg(line, sizeof(line), "type", fval(&f[3]));
		arg(line, sizeof(line), "fs", fval(&f[4]));
		if (gpt) {
			if (f[5].val[0] != '\0')
				arg(line, sizeof(line), "name", fval(&f[5]));
			if (f[6].cur == 1)
				arg(line, sizeof(line), "bootable", "yes");
		} else {
			if (f[5].cur == 1)
				arg(line, sizeof(line), "active", "yes");
			if (f[6].val[0] != '\0')
				arg(line, sizeof(line), "label", fval(&f[6]));
		}
		if (queue_line(t, line, err, sizeof(err)) == 0)
			return;
	}
}

static void
act_new(struct tui *t)
{
	const struct dt_disk *d = view(t);
	const struct dt_row *r = &t->rows[t->sel[t->cur]];
	const struct dt_outer *o;

	if (!d->haslabel && d->nouter == 0 && (d->table == DT_TAB_NONE ||
	    r->kind == DT_ROW_DISK)) {
		new_disk(t);
		return;
	}
	if (r->kind == DT_ROW_LFREE) {
		new_part(t, r->start, r->size);
		return;
	}
	if (r->kind == DT_ROW_OUTER) {
		o = &d->outer[r->index];
		if (o->openbsd && !d->haslabel) {
			new_part(t, o->start, o->size);
			return;
		}
	}
	if (r->kind == DT_ROW_OFREE) {
		new_entry(t, r->start, r->size, d->ofree[r->index].logical);
		return;
	}
	message(t, 1, "%s", "select free space (a free row) to make a "
	    "partition there");
}

static void
act_delete(struct tui *t)
{
	const struct dt_disk *d = view(t);
	char line[64], name[16], err[256], q[DT_INFOLEN];
	const char *w;

	/* On the disk row: init none, for a table with nothing in it (D27). */
	if (t->rows[t->sel[t->cur]].kind == DT_ROW_DISK) {
		w = d->table == DT_TAB_GPT ? "GPT" : "MBR";
		if (d->table == DT_TAB_NONE) {
			message(t, 1, "%s", "the disk has no table");
			return;
		}
		if (d->nouter != 0) {
			message(t, 1, "the %s has entries: delete them first, "
			    "then d here takes the table away", w);
			return;
		}
		if (d->haslabel) {
			message(t, 1, "%s", "the disk has a disklabel: d here "
			    "takes away only a table with nothing in it");
			return;
		}
		snprintf(q, sizeof(q), "Delete the %s of %s? The disk then has "
		    "no table.", w, base(t->disks[t->cur].name));
		if (!ask(t, "delete the table", q))
			return;
		if (queue_line(t, "init none", err, sizeof(err)) == -1)
			message(t, 1, "init none: %s", err);
		return;
	}
	if (target(t, &t->rows[t->sel[t->cur]], name, sizeof(name)) == -1) {
		message(t, 1, "%s", "select a partition to delete");
		return;
	}
	snprintf(line, sizeof(line), "delete %s", name);
	if (queue_line(t, line, err, sizeof(err)) == -1)
		message(t, 1, "%s: %s", line, err);
}

static void
act_format(struct tui *t)
{
	const struct dt_disk *d = view(t);
	const struct dt_row *r = &t->rows[t->sel[t->cur]];
	const struct dt_fs *fs = dt_row_fs(d, r);
	struct field f[2];
	char line[256], name[16], err[256] = "", about[128];
	int outer = r->kind == DT_ROW_OUTER;

	if (target(t, r, name, sizeof(name)) == -1) {
		message(t, 1, "%s", "select a partition to format");
		return;
	}
	if (fs != NULL && fs->kind != DT_FS_NONE)
		snprintf(about, sizeof(about), "This erases the %s filesystem "
		    "on %s.", dt_fs_name(fs->kind), name);
	else
		snprintf(about, sizeof(about), "A new filesystem on %s.", name);
	if (outer)
		field_choice(&f[0], "filesystem", fs_outerfmt,
		    NELEM(fs_outerfmt), fs != NULL ? dt_fs_name(fs->kind) :
		    NULL);
	else
		field_choice(&f[0], "filesystem", fs_format, NELEM(fs_format),
		    fs != NULL ? dt_fs_name(fs->kind) : NULL);
	field_text(&f[1], "label", "");
	for (;;) {
		if (!form(t, "format", about, f, 2, err[0] ? err : NULL))
			return;
		snprintf(line, sizeof(line), "format %s fs=%s", name,
		    fval(&f[0]));
		if (f[1].val[0] != '\0')
			arg(line, sizeof(line), "label", fval(&f[1]));
		if (queue_line(t, line, err, sizeof(err)) == 0)
			return;
	}
}

static void
act_check(struct tui *t)
{
	struct field f[1];
	char line[64], name[16], err[256] = "";

	if (target(t, &t->rows[t->sel[t->cur]], name, sizeof(name)) == -1) {
		message(t, 1, "%s", "select a partition to check");
		return;
	}
	field_choice(&f[0], "repair", noyes, 2, "no");
	for (;;) {
		if (!form(t, "check", "Check the filesystem; repair it only if "
		    "you ask.", f, 1, err[0] ? err : NULL))
			return;
		snprintf(line, sizeof(line), "check %s%s", name, f[0].cur == 1 ?
		    " repair=yes" : "");
		if (queue_line(t, line, err, sizeof(err)) == 0)
			return;
	}
}

static void act_duid(struct tui *);
static void reread(struct tui *);

static void
act_type(struct tui *t)
{
	const struct dt_disk *d = view(t);
	const struct dt_row *r = &t->rows[t->sel[t->cur]];
	const struct dt_outer *o;
	const char *list[NELEM(fstypes) + 1];
	struct field f[3];
	char line[256], name[16], err[256] = "", typ[48];
	int i, n, gpt = d->table == DT_TAB_GPT, before;

	if (r->kind == DT_ROW_DISK) {
		act_duid(t);
		return;
	}
	if (target(t, r, name, sizeof(name)) == -1) {
		message(t, 1, "%s", "select a partition to change");
		return;
	}
	if (r->kind == DT_ROW_PART) {
		for (n = 0; n < NELEM(fstypes); n++)
			list[n] = fstypes[n];
		dt_strlcpy(typ, dt_fstype_name(d->part[r->index].fstype),
		    sizeof(typ));
		for (i = 0; i < n; i++)
			if (strcmp(list[i], typ) == 0)
				break;
		if (i == n)
			list[n++] = typ;
		field_choice(&f[0], "fstype", list, n, typ);
		for (;;) {
			if (!form(t, "type", NULL, f, 1, err[0] ? err : NULL))
				return;
			snprintf(line, sizeof(line), "type %s fstype=%s", name,
			    fval(&f[0]));
			if (queue_line(t, line, err, sizeof(err)) == 0)
				return;
		}
	}

	/* An MBR or GPT entry: its type, and its flags. */
	o = &d->outer[r->index];
	dt_outer_typearg(d, r->index, typ, sizeof(typ));
	field_text(&f[0], "type", typ);
	if (gpt) {
		field_text(&f[1], "name", o->name);
		field_choice(&f[2], "bootable", noyes, 2, o->active ? "yes" :
		    "no");
	} else
		field_choice(&f[1], "active", noyes, 2, o->active ? "yes" :
		    "no");
	for (;;) {
		if (!form(t, "type and flags", "type: openbsd, efi, msdata, "
		    "linux, swap, or a GUID or two hex digits", f, gpt ? 3 : 2,
		    err[0] ? err : NULL))
			return;
		before = t->q[t->cur].n;
		err[0] = '\0';
		if (strcmp(f[0].val, typ) != 0) {
			snprintf(line, sizeof(line), "type %s", name);
			arg(line, sizeof(line), "type", f[0].val);
			if (queue_line(t, line, err, sizeof(err)) == -1)
				continue;
		}
		line[0] = '\0';
		if (gpt) {
			if (strcmp(f[1].val, o->name) != 0)
				arg(line, sizeof(line), "name", f[1].val);
			if (f[2].cur != (o->active != 0))
				arg(line, sizeof(line), "bootable",
				    fval(&f[2]));
		} else if (f[1].cur != (o->active != 0))
			arg(line, sizeof(line), "active", fval(&f[1]));
		if (line[0] != '\0') {
			char fl[300];

			snprintf(fl, sizeof(fl), "flags %s%s", name, line);
			if (queue_line(t, fl, err, sizeof(err)) == -1) {
				/* Both or neither: take the type back. */
				if (t->q[t->cur].n > before)
					undo(t);
				continue;
			}
		}
		if (t->q[t->cur].n == before)
			message(t, 0, "%s", "nothing changed");
		return;
	}
}

/*
 * t on the disk row: a new DUID (Phase 10), made at random, which the user
 * can change; and whether the lines of /etc/fstab follow it.
 */
static void
act_duid(struct tui *t)
{
	const struct dt_disk *d = view(t);
	struct field f[2];
	char line[128], about[160], def[17], err[256] = "";

	if (!d->haslabel) {
		message(t, 1, "%s", "the disk has no disklabel, which holds the "
		    "DUID");
		return;
	}
	if (dt_new_duid(def, sizeof(def)) == -1)
		def[0] = '\0';
	snprintf(about, sizeof(about), "The DUID now: %s. A new one, made at "
	    "random; you can type another (16 hexadecimal digits).",
	    d->duid[0] != '\0' ? d->duid : "<new>");
	field_text(&f[0], "new DUID", def);
	field_choice(&f[1], "change fstab", noyes, 2, "yes");
	for (;;) {
		if (!form(t, "new DUID", about, f, 2, err[0] ? err : NULL))
			return;
		snprintf(line, sizeof(line), "duid %s%s", f[0].val,
		    f[1].cur == 0 ? " fstab=no" : "");
		if (queue_line(t, line, err, sizeof(err)) == 0)
			return;
	}
}

/*
 * o: mount or unmount now, or swap on or off (Phase 10, D16): an action of
 * the screen, not an operation, and only with an empty queue. The disks
 * are read again after it.
 */
static void
act_now(struct tui *t)
{
	const struct dt_disk *d = &t->disks[t->cur];
	const struct dt_row *r = &t->rows[t->sel[t->cur]];
	const struct dt_part *p = NULL;
	struct field f[2];
	char why[256], q[256], out[512], err[256] = "";
	int k, rc;

	if (t->q[t->cur].n > 0) {
		message(t, 1, "apply or undo the queue of %s first",
		    base(d->name));
		return;
	}
	if (r->kind == DT_ROW_PART)
		p = &d->part[r->index];
	else if (r->kind == DT_ROW_OUTER) {
		for (k = 0; k < d->npart; k++)
			if (d->part[k].letter != 0 &&
			    d->part[k].origin == DT_FROM_OUTER &&
			    d->part[k].outer == r->index)
				p = &d->part[k];
		if (p == NULL) {
			message(t, 1, "%s", "the kernel shows no letter for this "
			    "entry");
			return;
		}
	} else {
		message(t, 1, "%s", "select a partition to mount or unmount");
		return;
	}
	if (dt_now_refused(d, p, 1, why, sizeof(why)) != NULL ||
	    dt_allowed(d->name, why, sizeof(why)) == -1) {
		message(t, 1, "%s", why);
		return;
	}
	if (p->use & DT_USE_MOUNTED) {
		snprintf(q, sizeof(q), "Unmount %s (%s%c) now?", p->mount,
		    d->name, p->letter);
		if (!ask(t, "unmount", q))
			return;
		rc = dt_umount_now(p, out, sizeof(out));
	} else if ((p->use & DT_USE_SWAP) || p->fstype == FS_SWAP) {
		snprintf(q, sizeof(q), "Swap %s /dev/%s%c now?", p->use &
		    DT_USE_SWAP ? "off" : "on", d->name, p->letter);
		if (!ask(t, p->use & DT_USE_SWAP ? "swap off" : "swap on", q))
			return;
		rc = dt_swap_now(d, p, !(p->use & DT_USE_SWAP), out,
		    sizeof(out));
	} else {
		field_text(&f[0], "mount point", p->mount);
		field_choice(&f[1], "read-only", noyes, 2,
		    strcmp(p->fs.problem, "not clean") == 0 ? "yes" : "no");
		for (;;) {
			t->ok = "mount";
			rc = form(t, "mount now", "Mount the filesystem now, on "
			    "a folder that is there.", f, 2, err[0] ? err :
			    NULL);
			t->ok = NULL;
			if (!rc)
				return;
			if (f[0].val[0] != '/')
				snprintf(err, sizeof(err), "%s", "give the full "
				    "path of a folder, such as /mnt");
			else if (dt_now_refused(d, p, f[1].cur, why,
			    sizeof(why)) != NULL)
				snprintf(err, sizeof(err), "%s", why);
			else
				break;
		}
		rc = dt_mount_now(d, p, f[0].val, f[1].cur, out, sizeof(out));
	}
	reread(t);
	message(t, rc != 0, "%s", out);
}

/* e: a new label for the FAT or ext2 filesystem of the selected row. */
static void
act_relabel(struct tui *t)
{
	const struct dt_disk *d = view(t);
	const struct dt_row *r = &t->rows[t->sel[t->cur]];
	const struct dt_fs *fs;
	struct field f[2];
	char line[256], name[16], about[200], err[256] = "";
	int max, same;

	if (target(t, r, name, sizeof(name)) == -1) {
		message(t, 1, "%s", "select a partition with a FAT or ext2 "
		    "filesystem");
		return;
	}
	fs = r->kind == DT_ROW_PART ? &d->part[r->index].fs :
	    &d->outerfs[r->index];
	switch (fs->kind) {
	case DT_FS_FAT12:
	case DT_FS_FAT16:
	case DT_FS_FAT32:
		max = 11;
		break;
	case DT_FS_EXT2:
		max = 16;
		break;
	case DT_FS_NONE:
		message(t, 1, "%s", "there is no filesystem to relabel");
		return;
	default:
		message(t, 1, "only FAT and ext2 take a label; this is %s",
		    dt_fs_name(fs->kind));
		return;
	}
	snprintf(about, sizeof(about), "A new label for the %s filesystem, "
	    "with no format: %d characters at most; empty: no label. New %s: "
	    "a random one.", dt_fs_name(fs->kind), max, fs->kind ==
	    DT_FS_EXT2 ? "UUID" : "volume ID");
	field_text(&f[0], "label", fs->label);
	field_choice(&f[1], fs->kind == DT_FS_EXT2 ? "new UUID" :
	    "new volume ID", noyes, 2, "no");
	for (;;) {
		if (!form(t, "relabel", about, f, 2, err[0] ? err : NULL))
			return;
		/* The label as it is, and a new UUID: the uuid line only. */
		same = strcmp(f[0].val, fs->label) == 0;
		if (!same || f[1].cur == 0) {
			snprintf(line, sizeof(line), f[0].val[0] == '\0' ||
			    strchr(f[0].val, ' ') != NULL ?
			    "relabel %s label=\"%s\"" : "relabel %s label=%s",
			    name, f[0].val);
			if (queue_line(t, line, err, sizeof(err)) == -1)
				continue;
		}
		if (f[1].cur == 0)
			return;
		snprintf(line, sizeof(line), "uuid %s new", name);
		if (queue_line(t, line, err, sizeof(err)) == 0)
			return;
		/* The relabel goes too: the form shows both again. */
		if (!same)
			undo(t);
	}
}

static void
act_mount(struct tui *t)
{
	const struct dt_disk *d = view(t);
	const struct dt_row *r = &t->rows[t->sel[t->cur]];
	struct field f[1];
	char line[256], err[256] = "";

	if (r->kind != DT_ROW_PART) {
		message(t, 1, "%s", "mount points are for disklabel partitions");
		return;
	}
	field_text(&f[0], "mount point", d->part[r->index].mount);
	for (;;) {
		if (!form(t, "mount point", "For /etc/fstab; empty: none.", f, 1,
		    err[0] ? err : NULL))
			return;
		snprintf(line, sizeof(line), "mount %c", d->part[r->index].letter);
		arg(line, sizeof(line), "path", f[0].val[0] != '\0' ? f[0].val :
		    "none");
		if (queue_line(t, line, err, sizeof(err)) == 0)
			return;
	}
}

/* Saves the queue as a FILE for disktool apply. */
/*
 * On the disk row: the steps that let a disk that has grown use its new
 * space. Each line that the disk needs goes in the queue: the backup GPT
 * to the end, the OpenBSD partition to the end, the OpenBSD area, and the
 * last partition of the label to the end.
 */
static void
grow_disk(struct tui *t)
{
	static char want[5][DT_INFOLEN], ask_text[DT_INFOLEN * 2];
	struct dt_queue *tq;
	struct dt_disk *tmp, *d;
	const struct dt_part *p, *last;
	char line[64], err[256];
	int i, n = 0, k;

	if ((tq = malloc(sizeof(*tq))) == NULL ||
	    (tmp = malloc(sizeof(*tmp))) == NULL) {
		free(tq);
		message(t, 1, "%s", "out of memory");
		return;
	}
	*tq = t->q[t->cur];
	*tmp = t->pv[t->cur];
	d = tmp;
	for (i = 0; i < 4; i++) {
		line[0] = '\0';
		if (i == 0 && d->table == DT_TAB_GPT)
			snprintf(line, sizeof(line), "%s", "gpt-fix-end");
		else if (i == 1 && d->obsd >= 0)
			snprintf(line, sizeof(line), "resize %s%d size=rest",
			    d->table == DT_TAB_GPT ? "gpt" : "mbr",
			    d->outer[d->obsd].index);
		else if (i == 2 && d->haslabel)
			snprintf(line, sizeof(line), "%s", "area end=max");
		else if (i == 3 && d->haslabel) {
			last = NULL;
			for (k = 0; k < d->npart; k++) {
				p = &d->part[k];
				if (p->letter != 0 && p->letter != 'c' &&
				    p->origin == DT_OWN && (last == NULL ||
				    p->off + p->size > last->off + last->size))
					last = p;
			}
			if (last != NULL)
				snprintf(line, sizeof(line), "resize %c size=rest",
				    last->letter);
		}
		if (line[0] != '\0' && dt_queue_add(tq, line, d, err,
		    sizeof(err)) == 1)
			dt_strlcpy(want[n++], line, DT_INFOLEN);
	}
	free(tq);
	free(tmp);
	if (n == 0) {
		message(t, 1, "%s", "nothing to do: the tables use the whole "
		    "disk, and the last partition cannot grow");
		return;
	}
	snprintf(ask_text, sizeof(ask_text), "Use the space at the end of the "
	    "disk? This queues:");
	for (i = 0; i < n; i++) {
		strlcat(ask_text, i == 0 ? " " : "; ", sizeof(ask_text));
		strlcat(ask_text, want[i], sizeof(ask_text));
	}
	strlcat(ask_text, ".", sizeof(ask_text));
	if (!ask(t, "use the new space", ask_text))
		return;
	for (i = 0; i < n; i++)
		if (queue_line(t, want[i], err, sizeof(err)) == -1) {
			message(t, 1, "%s: %s", want[i], err);
			return;
		}
	message(t, 0, "queued %d change%s for the new space", n, n == 1 ? "" :
	    "s");
}

static void
act_resize(struct tui *t)
{
	const struct dt_disk *d = view(t);
	const struct dt_row *r = &t->rows[t->sel[t->cur]];
	struct field f[1];
	char line[128], name[16], err[256] = "", about[160], hs[16], hm[16];
	uint64_t most;

	if (r->kind == DT_ROW_DISK) {
		grow_disk(t);
		return;
	}
	if (target(t, r, name, sizeof(name)) == -1) {
		message(t, 1, "%s", "select a partition to resize, or the disk "
		    "row to use the space at the end of the disk");
		return;
	}
	most = dt_resize_room(d, r->kind == DT_ROW_PART ?
	    d->part[r->index].letter : 0, r->kind == DT_ROW_OUTER ?
	    d->outer[r->index].index : -1);
	dt_human(r->size * d->secsize, hs, sizeof(hs));
	dt_human(most * d->secsize, hm, sizeof(hm));
	if (most > r->size)
		snprintf(about, sizeof(about), "%s is %s; it can grow to %s "
		    "(rest). Its start stays.", name, hs, hm);
	else
		snprintf(about, sizeof(about), "%s is %s, with no free space "
		    "right after it. Its start stays.", name, hs);
	field_text(&f[0], "new size", most > r->size ? "rest" : "");
	for (;;) {
		if (!form(t, "resize", about, f, 1, err[0] ? err : NULL))
			return;
		snprintf(line, sizeof(line), "resize %s", name);
		arg(line, sizeof(line), "size", fval(&f[0]));
		if (queue_line(t, line, err, sizeof(err)) == 0)
			return;
	}
}

/*
 * Move: the new start, as a sector, +SIZE or -SIZE from where it is, or
 * start or end of the free space around it (on a 1 MiB boundary when
 * that fits).
 */
static void
act_move(struct tui *t)
{
	const struct dt_disk *d = view(t);
	const struct dt_row *r = &t->rows[t->sel[t->cur]];
	struct field f[1];
	char line[128], name[16], err[256] = "", about[300], hs[16], hb[16];
	char ha[16];
	const char *v;
	uint64_t lo, hi, at, amt, a = (1024 * 1024) / d->secsize;

	if (target(t, r, name, sizeof(name)) == -1) {
		message(t, 1, "%s", "select a partition to move");
		return;
	}
	if (a == 0)
		a = 1;
	dt_move_room(d, r->kind == DT_ROW_PART ? d->part[r->index].letter : 0,
	    r->kind == DT_ROW_OUTER ? d->outer[r->index].index : -1, &lo, &hi);
	dt_human(r->size * d->secsize, hs, sizeof(hs));
	dt_human((r->start - lo) * d->secsize, hb, sizeof(hb));
	dt_human((hi - r->start - r->size) * d->secsize, ha, sizeof(ha));
	if (r->kind == DT_ROW_OUTER && d->outer[r->index].openbsd)
		snprintf(about, sizeof(about), "%s, the OpenBSD partition (%s), "
		    "starts at sector %llu, with %s free before it and %s after "
		    "it. Its disklabel and letters move with it, with their "
		    "data. New start: a sector, +SIZE or -SIZE (such as -64M), "
		    "start or end.", name, hs, (unsigned long long)r->start, hb,
		    ha);
	else
		snprintf(about, sizeof(about), "%s (%s) starts at sector %llu, "
		    "with %s free before it and %s after it. The data moves with "
		    "it. New start: a sector, +SIZE or -SIZE (such as -64M), "
		    "start or end.", name, hs, (unsigned long long)r->start, hb,
		    ha);
	field_text(&f[0], "new start", "");
	for (;;) {
		if (!form(t, "move", about, f, 1, err[0] ? err : NULL))
			return;
		v = fval(&f[0]);
		if (strcmp(v, "start") == 0) {
			at = (lo + a - 1) / a * a;
			if (at + r->size > hi)
				at = lo;
		} else if (strcmp(v, "end") == 0) {
			at = (hi - r->size) / a * a;
			if (at < lo)
				at = hi - r->size;
		} else if (v[0] == '+' || v[0] == '-') {
			if (dt_amount(d, v + 1, &amt, err, sizeof(err)) == -1)
				continue;
			if (v[0] == '-' && amt > r->start) {
				snprintf(err, sizeof(err), "%s starts at sector "
				    "%llu", name, (unsigned long long)r->start);
				continue;
			}
			at = v[0] == '+' ? r->start + amt : r->start - amt;
		} else if (dt_amount(d, v, &at, err, sizeof(err)) == -1)
			continue;
		snprintf(line, sizeof(line), "move %s at=%llu", name,
		    (unsigned long long)at);
		if (queue_line(t, line, err, sizeof(err)) == 0)
			return;
	}
}

/*
 * The new partition that copy offers on disk d: its first free letter (part
 * set), or its first free GPT or MBR entry.
 */
static void
copy_default(const struct dt_disk *d, int part, char *def, size_t size)
{
	int i, k;

	def[0] = '\0';
	if (part) {
		for (i = 0; i < DT_MAXPART; i++)
			if (i != 'c' - 'a' && (!d->haslabel || i >= d->npart ||
			    d->part[i].letter == 0)) {
				snprintf(def, size, "%c", 'a' + i);
				return;
			}
		return;
	}
	for (i = 0; i < 128; i++) {
		for (k = 0; k < d->nouter; k++)
			if (d->outer[k].index == i)
				break;
		if (k == d->nouter)
			break;
	}
	snprintf(def, size, "%s%d", d->table == DT_TAB_GPT ? "gpt" : "mbr", i);
}

/*
 * Copy: to a new partition of the same size, on this disk or on another
 * one (the line goes in the queue of that disk). When the disk changes and
 * the new partition is still the one offered, the form offers the first
 * free one of that disk, and shows it before it queues.
 */
static void
act_copy(struct tui *t)
{
	const struct dt_disk *d = view(t);
	const struct dt_row *r = &t->rows[t->sel[t->cur]];
	const char *disks[64];
	struct field f[3];
	char line[512], name[16], err[256] = "", about[200], hs[16], def[16];
	char other[16];
	int k, n, src = t->cur, shown = t->cur, part = r->kind == DT_ROW_PART;

	if (target(t, r, name, sizeof(name)) == -1) {
		message(t, 1, "%s", "select a partition to copy");
		return;
	}
	for (n = 0; n < t->ndisks && n < 64; n++)
		disks[n] = t->disks[n].name;
	copy_default(d, part, def, sizeof(def));
	dt_human(r->size * d->secsize, hs, sizeof(hs));
	snprintf(about, sizeof(about), "A new partition of %s, with the data "
	    "of %s, in free space of the disk you choose. Start: empty for "
	    "the first free space where it fits.", hs, name);
	field_choice(&f[0], "disk", disks, n, t->disks[src].name);
	field_text(&f[1], "new partition", def);
	field_text(&f[2], "start sector", "");
	for (;;) {
		if (!form(t, "copy", about, f, 3, err[0] ? err : NULL))
			return;
		k = f[0].cur;
		if (k != shown) {
			copy_default(&t->pv[k], part, other, sizeof(other));
			shown = k;
			if (strcmp(f[1].val, def) == 0 &&
			    strcmp(other, def) != 0) {
				dt_strlcpy(f[1].val, other, sizeof(f[1].val));
				dt_strlcpy(def, other, sizeof(def));
				snprintf(err, sizeof(err), "%s: the first free "
				    "one of %s; enter queues it", def,
				    base(t->disks[k].name));
				continue;
			}
			dt_strlcpy(def, other, sizeof(def));
		}
		if (k == src)
			snprintf(line, sizeof(line), "copy %s", name);
		else
			snprintf(line, sizeof(line), "copy %s:%s",
			    t->disks[src].name, name);
		arg(line, sizeof(line), "to", fval(&f[1]));
		if (f[2].val[0] != '\0')
			arg(line, sizeof(line), "at", fval(&f[2]));
		if (queue_on(t, k, line, err, sizeof(err)) == 0)
			return;
	}
}

/*
 * s: softraid on the selected partition. A chunk that is attached:
 * detach. One with good metadata: attach, with the other chunks of the
 * same volume (by its UUID) that are on the screen. Else (no metadata, or
 * metadata of another version or damaged): a new volume.
 */
static void
act_softraid(struct tui *t)
{
	static const char *const levels[] = { "raid1", "crypto" };
	const struct dt_disk *d = view(t), *o;
	const struct dt_row *r = &t->rows[t->sel[t->cur]];
	const struct dt_part *p, *q;
	struct field f[2];
	char line[512], err[256] = "", with[256] = "", about[256], one[300];
	size_t len;
	int k, i;

	if (r->kind != DT_ROW_PART || d->part[r->index].letter == 'c') {
		message(t, 1, "%s", "select a disklabel partition: a softraid "
		    "chunk is a partition of fstype RAID");
		return;
	}
	p = &d->part[r->index];
	if (p->srdev[0] != '\0' && (p->use & DT_USE_RAID)) {
		snprintf(line, sizeof(line), "detach %c", p->letter);
		if (queue_line(t, line, err, sizeof(err)) == -1)
			message(t, 1, "%s", err);
		return;
	}
	if (p->sr.valid && p->sr.problem[0] == '\0') {
		for (k = 0; k < t->ndisks; k++) {
			o = &t->disks[k];
			for (i = 0; i < o->npart; i++) {
				q = &o->part[i];
				if (q->letter == 0 || !q->sr.valid ||
				    q->sr.problem[0] != '\0' ||
				    strcmp(q->sr.uuid, p->sr.uuid) != 0 ||
				    (k == t->cur && q->letter == p->letter))
					continue;
				if (k == t->cur)
					snprintf(one, sizeof(one), "%c", q->letter);
				else
					snprintf(one, sizeof(one), "%s:%c", o->name,
					    q->letter);
				len = strlen(with);
				snprintf(with + len, sizeof(with) - len, "%s%s",
				    len > 0 ? "," : "", one);
			}
		}
		snprintf(about, sizeof(about), "Attach the %s volume of %c again "
		    "(chunk %u of %u). Other chunks: such as sd2:a, with "
		    "commas.%s", dt_sr_level(p->sr.level), p->letter,
		    p->sr.chunkid + 1, p->sr.nchunk, p->sr.level == 'C' ?
		    " bioctl asks for the passphrase when Apply runs." : "");
		field_text(&f[0], "other chunks", with);
		for (;;) {
			if (!form(t, "attach", about, f, 1, err[0] ? err : NULL))
				return;
			snprintf(line, sizeof(line), "attach %c", p->letter);
			if (f[0].val[0] != '\0')
				arg(line, sizeof(line), "with", fval(&f[0]));
			if (queue_line(t, line, err, sizeof(err)) == 0)
				return;
		}
	}
	snprintf(about, sizeof(about), "A new softraid volume on %c, of fstype "
	    "RAID. RAID 1: the other chunks, such as sd2:a, with commas. "
	    "CRYPTO: bioctl asks for the passphrase when Apply runs.",
	    p->letter);
	field_choice(&f[0], "level", levels, 2, "raid1");
	field_text(&f[1], "other chunks", "");
	for (;;) {
		if (!form(t, "softraid", about, f, 2, err[0] ? err : NULL))
			return;
		snprintf(line, sizeof(line), "softraid %c level=%s", p->letter,
		    levels[f[0].cur]);
		if (f[1].val[0] != '\0')
			arg(line, sizeof(line), "with", fval(&f[1]));
		if (queue_line(t, line, err, sizeof(err)) == 0)
			return;
	}
}

/* Find (Phase 13). */

struct finding {
	struct tui	*t;
	const char	*name;
	struct timespec	 last;
	int		 shown;		/* the box is on the screen */
};

/* The box of the search: how far it is. Esc or q stops it. */
static int
find_progress(uint64_t done, uint64_t total, int found, void *arg)
{
	struct finding *fg = arg;
	struct timespec now;
	char hd[16], ht[16], line[DT_INFOLEN];
	int ch, w, y0, x0, pct;

	clock_gettime(CLOCK_MONOTONIC, &now);
	if (fg->shown && (now.tv_sec - fg->last.tv_sec) * 1000 +
	    (now.tv_nsec - fg->last.tv_nsec) / 1000000 < 200 && done < total)
		return 0;
	fg->last = now;
	if (!fg->shown) {
		draw(fg->t);
		fg->shown = 1;
	}
	if (!too_small()) {
		pct = total == 0 ? 100 : (int)(done * 100 / total);
		dt_human(done * view(fg->t)->secsize, hd, sizeof(hd));
		dt_human(total * view(fg->t)->secsize, ht, sizeof(ht));
		snprintf(line, sizeof(line), "%d%%, %s of %s, %d found", pct, hd,
		    ht, found);
		w = 56;
		y0 = (LINES - 5) / 2;
		x0 = (COLS - w) / 2;
		draw_box(y0, x0, 5, w, fg->name);
		mvaddnstr(y0 + 2, x0 + 2, line, w - 4);
		mvaddstr(y0 + 4, x0 + w - 13, " esc: stop ");
		move(LINES - 1, COLS - 1);
		refresh();
	}
	nodelay(stdscr, TRUE);
	ch = getch();
	nodelay(stdscr, FALSE);
	return ch == KEY_ESC || ch == 'q';
}

/* The line of find i in the list. */
static void
find_item(const struct dt_disk *d, const struct dt_found *f, char *buf,
    size_t size)
{
	char hs[16];

	dt_human(f->size * d->secsize, hs, sizeof(hs));
	snprintf(buf, size, "%-10s sectors %llu to %llu  %s%s%s%s",
	    dt_found_name(f), (unsigned long long)f->start,
	    (unsigned long long)(f->start + f->size - 1), hs,
	    f->label[0] != '\0' ? "  \"" : "", f->label,
	    f->label[0] != '\0' ? "\"" : "");
}

/*
 * The list of the finds. Enter puts the lines that recover the selected
 * one in the queue; the list stays, and shows what the queue holds now.
 */
static void
find_list(struct tui *t, struct dt_finds *fd, const char *title,
    char (*lines)[DT_INFOLEN], int max)
{
	static char in[2][DT_INFOLEN], out[8][DT_INFOLEN];
	static const char foot[] = " enter: recover   esc: close ";
	char item[DT_INFOLEN], err[256];
	struct dt_queue *q = &t->q[t->cur];
	int ch, i, n, k, w, h, y0, x0, sel = 0, top = 0, body, was;

	for (;;) {
		draw(t);
		if (too_small())
			goto key;
		w = COLS - 4 < 96 ? COLS - 4 : 96;
		body = fd->n;
		if (body > LINES - 12)
			body = LINES - 12;
		h = body + 9;
		y0 = (LINES - h) / 2;
		x0 = (COLS - w) / 2;
		if (sel < top)
			top = sel;
		if (sel >= top + body)
			top = sel - body + 1;
		draw_box(y0, x0, h, w, title);
		for (i = 0; i < body && top + i < fd->n; i++) {
			find_item(&t->pv[t->cur], &fd->f[top + i], item,
			    sizeof(item));
			snprintf(in[0], DT_INFOLEN, "%c %s", top + i == sel ?
			    '>' : ' ', item);
			if (top + i == sel)
				attron(sel_attr(t));
			put(y0 + 2 + i, x0 + 2, w - 4, in[0]);
			if (top + i == sel)
				attroff(sel_attr(t));
		}
		/*
		 * The selected find: more about it, and what enter does, two
		 * lines each at most.
		 */
		snprintf(in[0], DT_INFOLEN, "%s", fd->f[sel].text);
		if (dt_found_held(&t->pv[t->cur], &fd->f[sel]))
			snprintf(in[1], DT_INFOLEN, "%s", "in the queue now");
		else if ((n = dt_recover_lines(&t->pv[t->cur], fd, sel, lines,
		    max)) == -1)
			snprintf(in[1], DT_INFOLEN, "no recover: %s", lines[0]);
		else if (n == 1)
			snprintf(in[1], DT_INFOLEN, "enter queues: %s", lines[0]);
		else
			snprintf(in[1], DT_INFOLEN, "enter queues %d lines: %s, "
			    "and a line for each entry", n, lines[0]);
		for (k = 0; k < 2; k++) {
			n = in[k][0] == '\0' ? 0 : wrap(&in[k], 1, w - 4, out, 2);
			for (i = 0; i < 2; i++)
				put(y0 + h - 6 + 2 * k + i, x0 + 2, w - 4,
				    i < n ? out[i] : "");
		}
		mvaddstr(y0 + h - 1, x0 + w - 2 - (int)strlen(foot), foot);
		move(LINES - 1, COLS - 1);
		refresh();
key:
		switch (ch = getch()) {
		case KEY_UP: case 'k':
			if (sel > 0)
				sel--;
			break;
		case KEY_DOWN: case 'j':
			if (sel < fd->n - 1)
				sel++;
			break;
		case KEY_HOME:
			sel = 0;
			break;
		case KEY_END:
			sel = fd->n - 1;
			break;
		case '\n': case '\r': case KEY_ENTER:
			if (dt_found_held(&t->pv[t->cur], &fd->f[sel]))
				break;
			if ((n = dt_recover_lines(&t->pv[t->cur], fd, sel,
			    lines, max)) == -1)
				break;
			if (n > 1 && !ask(t, "recover the GPT", "init gpt "
			    "replaces the table of the disk with a new GPT, "
			    "and a line for each entry of the GPT that find saw "
			    "puts it back. Put them in the queue?"))
				break;
			was = q->n;
			for (k = 0; k < n; k++)
				if (queue_line(t, lines[k], err, sizeof(err)) == -1)
					break;
			if (k < n) {
				q->n = was;
				dt_queue_preview(q, &t->pv[t->cur]);
				load_rows(t);
				message(t, 1, "%s", err);
				return;
			}
			if (n > 1)
				message(t, 0, "queued: %s, and %d more lines",
				    lines[0], n - 1);
			break;
		case CTRL('l'):
			clearok(curscr, TRUE);
			break;
		case KEY_ESC: case 'q':
			return;
		default:
			break;
		}
	}
}

/*
 * L: the quick search for lost partitions, in the free space of the disk
 * as it is now, or on the whole disk (the question has no default). It only
 * reads; the finds go in a list.
 */
static void
act_find(struct tui *t)
{
	static char lines[129][DT_INFOLEN];
	static char msg[2][DT_INFOLEN];
	struct dt_disk *d = &t->disks[t->cur];
	struct dt_finds *fd;
	struct finding fg;
	struct dt_src src;
	char err[256], title[128], hs[16];
	int ch, whole, rc;

	if (d->unplugged) {
		message(t, 1, "%s is not plugged in: find reads the disk",
		    base(d->name));
		return;
	}
	ch = choose(t, "find lost partitions", "The quick search reads a "
	    "few sectors at each place where a partition can start. Where?",
	    " f: the free space   w: the whole disk   esc: cancel ", "fw");
	if (ch == 0)
		return;
	whole = ch == 'w';
	if ((d->image ? dt_open_image(d->name, d->secsize, &src, err,
	    sizeof(err)) : dt_open_disk(d->name, &src, err, sizeof(err))) == -1) {
		message(t, 1, "%s", err);
		return;
	}
	if ((fd = malloc(sizeof(*fd))) == NULL) {
		dt_close(&src);
		message(t, 1, "%s", "out of memory");
		return;
	}
	memset(&fg, 0, sizeof(fg));
	fg.t = t;
	snprintf(title, sizeof(title), "find on %s", base(d->name));
	fg.name = title;
	rc = dt_find(&src, d, whole, find_progress, &fg, fd);
	dt_close(&src);
	if (rc == -1) {
		free(fd);
		message(t, 1, "%s", "out of memory");
		return;
	}
	dt_human(fd->looked * d->secsize, hs, sizeof(hs));
	if (fd->n == 0) {
		snprintf(msg[0], DT_INFOLEN, "%s %s of %s (%s): no filesystem, "
		    "disklabel or GPT starts where the quick search looks.",
		    fd->stopped ? "Stopped in" : "Nothing found in",
		    whole ? "the whole disk" : "the free space", base(d->name),
		    hs);
		snprintf(msg[1], DT_INFOLEN, "%s", whole ? "" : "w after L "
		    "searches the whole disk.");
		dialogue(t, "find", msg, whole ? 1 : 2, NULL);
		free(fd);
		return;
	}
	snprintf(title, sizeof(title), "found on %s: %d%s, in %s (%s)%s",
	    base(d->name), fd->n, fd->more > 0 ? " and more" : "", whole ?
	    "the whole disk" : "the free space", hs, fd->stopped ?
	    ", stopped" : "");
	find_list(t, fd, title, lines, 129);
	free(fd);
}

static void
act_save(struct tui *t)
{
	const struct dt_queue *q = &t->q[t->cur];
	struct field f[1];
	char def[300], err[512] = "", head[512];
	FILE *fp;
	int fd, i, rc;

	if (q->n == 0) {
		message(t, 1, "%s", "the queue is empty: there is nothing to "
		    "save");
		return;
	}
	snprintf(def, sizeof(def), "disktool-%s.ops", base(t->disks[t->cur].name));
	field_text(&f[0], "file", def);
	for (;;) {
		t->ok = "save";
		rc = form(t, "save the queue", "disktool can write in the "
		    "current folder and in /tmp only.", f, 1, err[0] ? err :
		    NULL);
		t->ok = NULL;
		if (!rc)
			return;
		fd = open(f[0].val, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd == -1 || (fp = fdopen(fd, "w")) == NULL) {
			snprintf(err, sizeof(err), "cannot write %s: %s",
			    f[0].val, strerror(errno));
			if (fd != -1)
				close(fd);
			continue;
		}
		snprintf(head, sizeof(head), "# The queue of %s, saved by "
		    "disktool %s.\n", t->disks[t->cur].name, DT_VERSION);
		fputs(head, fp);
		for (i = 0; i < q->n; i++)
			fprintf(fp, "%s\n", q->op[i].text);
		if (fclose(fp) != 0) {
			snprintf(err, sizeof(err), "cannot write %s: %s",
			    f[0].val, strerror(errno));
			continue;
		}
		message(t, 0, "saved %d operation%s in %s", q->n, q->n == 1 ?
		    "" : "s", f[0].val);
		return;
	}
}

/* Reads disk name into d, with what is in use now; err says why not. */
static int
read_disk(const char *name, struct dt_disk *d, char *err, size_t esize)
{
	struct dt_src src;
	struct dt_uses us;
	int rc;

	if (dt_open_disk(name, &src, err, esize) == -1)
		return -1;
	rc = dt_disk_read(&src, d);
	dt_close(&src);
	if (rc == -1) {
		snprintf(err, esize, "%s", "sector 0 cannot be read");
		return -1;
	}
	dt_uses_load(&us);
	dt_uses_apply(&us, d);
	dt_uses_free(&us);
	dt_disk_check(d);
	return 0;
}

/* Reads the image of old again, from its file, into d. */
static int
read_image(const struct dt_disk *old, struct dt_disk *d, char *err,
    size_t esize)
{
	struct dt_src src;
	int rc;

	if (dt_open_image(old->name, old->secsize, &src, err, esize) == -1)
		return -1;
	rc = dt_disk_read(&src, d);
	dt_close(&src);
	if (rc == -1) {
		snprintf(err, esize, "%s", "sector 0 cannot be read");
		return -1;
	}
	dt_disk_check(d);
	return 0;
}

/* The queues point at the disks: after the array moves, again. */
static void
rebase(struct tui *t)
{
	int i;

	for (i = 0; i < t->ndisks; i++)
		t->q[i].base = &t->disks[i];
}

/* One more disk on the screen, at the end. */
static int
add_disk(struct tui *t, const struct dt_disk *d)
{
	struct dt_disk *nd;
	struct dt_queue *nq;
	int *ni, k = t->ndisks;

	if ((nd = reallocarray(t->disks, k + 1, sizeof(*nd))) == NULL)
		return -1;
	t->disks = nd;
	rebase(t);
	if ((nd = reallocarray(t->pv, k + 1, sizeof(*nd))) == NULL)
		return -1;
	t->pv = nd;
	if ((nq = reallocarray(t->q, k + 1, sizeof(*nq))) == NULL)
		return -1;
	t->q = nq;
	if ((ni = reallocarray(t->sel, k + 1, sizeof(*ni))) == NULL)
		return -1;
	t->sel = ni;
	if ((ni = reallocarray(t->top, k + 1, sizeof(*ni))) == NULL)
		return -1;
	t->top = ni;
	t->disks[k] = *d;
	t->pv[k] = *d;
	t->sel[k] = t->top[k] = 0;
	t->ndisks = k + 1;
	rebase(t);
	queue_reset(t, k);
	return 0;
}

/* Disk k goes from the screen (a volume that was detached). */
static void
drop_disk(struct tui *t, int k)
{
	int n = t->ndisks - k - 1;

	memmove(&t->disks[k], &t->disks[k + 1], n * sizeof(t->disks[0]));
	memmove(&t->pv[k], &t->pv[k + 1], n * sizeof(t->pv[0]));
	memmove(&t->q[k], &t->q[k + 1], n * sizeof(t->q[0]));
	memmove(&t->sel[k], &t->sel[k + 1], n * sizeof(t->sel[0]));
	memmove(&t->top[k], &t->top[k + 1], n * sizeof(t->top[0]));
	t->ndisks--;
	rebase(t);
	if (t->cur > k || t->cur >= t->ndisks)
		t->cur--;
}

/* Has volume v a chunk on a disk of the screen? */
static int
ours(const struct tui *t, const struct dt_biovol *v)
{
	char disk[24];
	int i, k, letter;

	for (i = 0; i < v->nchunk; i++)
		for (k = 0; k < t->ndisks; k++)
			if (dt_devname(v->chunk[i], disk, sizeof(disk),
			    &letter) == 0 && strcmp(disk, t->disks[k].name) == 0)
				return 1;
	return 0;
}

/*
 * After Apply of softraid, attach or detach: a volume that was detached
 * goes from the screen, the other disks with an empty queue are read again
 * (for their chunks), and a new volume of their chunks comes on. The names
 * of the new disks go in added.
 */
static void
refresh_volumes(struct tui *t, char *added, size_t size)
{
	const struct dt_biovol *v;
	struct dt_disk *d;
	struct dt_uses us;
	char why[256];
	size_t len;
	int i, k;

	added[0] = '\0';
	if ((d = malloc(sizeof(*d))) == NULL)
		return;
	dt_uses_load(&us);
	for (k = t->ndisks - 1; us.bio.ok && k >= 0; k--)
		if (k != t->cur && t->disks[k].isvol && t->q[k].n == 0 &&
		    dt_bio_volume(&us.bio, t->disks[k].name) == NULL)
			drop_disk(t, k);
	for (k = 0; k < t->ndisks; k++)
		if (k != t->cur && t->q[k].n == 0 && !t->disks[k].image &&
		    read_disk(t->disks[k].name, d, why, sizeof(why)) == 0) {
			t->disks[k] = *d;
			t->pv[k] = *d;
		}
	for (i = 0; us.bio.ok && i < us.bio.nvol; i++) {
		v = &us.bio.vol[i];
		for (k = 0; k < t->ndisks; k++)
			if (strcmp(t->disks[k].name, v->dev) == 0)
				break;
		if (k < t->ndisks || !ours(t, v) || read_disk(v->dev, d, why,
		    sizeof(why)) == -1 || add_disk(t, d) == -1)
			continue;
		len = strlen(added);
		snprintf(added + len, size - len, "%s%s", len > 0 ? ", " : "",
		    v->dev);
	}
	dt_uses_free(&us);
	free(d);
}

/*
 * The names of hw.disknames, as ",sd0,sd1,": CD, RAM and floppy drives
 * left out, as at the start (main.c). The pledge of the screen does not
 * allow this sysctl(2), so sysctl(8) reads it.
 */
static void
disk_names(char *out, size_t size)
{
	char buf[1024], *p, *name, *colon;
	size_t len = 0;
	ssize_t r;
	pid_t pid;
	int fd[2], st;

	dt_strlcpy(out, ",", size);
	if (pipe(fd) == -1)
		return;
	switch (pid = fork()) {
	case -1:
		close(fd[0]);
		close(fd[1]);
		return;
	case 0:
		close(fd[0]);
		if (dup2(fd[1], STDOUT_FILENO) == -1)
			_exit(127);
		if ((st = open("/dev/null", O_RDWR)) != -1) {
			dup2(st, STDIN_FILENO);
			dup2(st, STDERR_FILENO);
		}
		execl("/sbin/sysctl", "sysctl", "-n", "hw.disknames",
		    (char *)NULL);
		_exit(127);
	}
	close(fd[1]);
	while (len < sizeof(buf) - 1 && ((r = read(fd[0], buf + len,
	    sizeof(buf) - 1 - len)) > 0 || (r == -1 && errno == EINTR)))
		if (r > 0)
			len += r;
	close(fd[0]);
	while (waitpid(pid, &st, 0) == -1 && errno == EINTR)
		;
	buf[len] = '\0';
	buf[strcspn(buf, "\n")] = '\0';
	for (p = buf; (name = strsep(&p, ",")) != NULL;) {
		if ((colon = strchr(name, ':')) != NULL)
			*colon = '\0';
		if (*name == '\0' || strncmp(name, "cd", 2) == 0 ||
		    strncmp(name, "rd", 2) == 0 || strncmp(name, "fd", 2) == 0)
			continue;
		strlcat(out, name, size);
		strlcat(out, ",", size);
	}
}

/* The disks that came after the start: "sd4 is new", in buf. */
static void
new_disks(const struct tui *t, char *buf, size_t size)
{
	char now[1024], one[40], *p, *name;
	int n = 0;

	buf[0] = '\0';
	disk_names(now, sizeof(now));
	for (p = now; (name = strsep(&p, ",")) != NULL;) {
		if (*name == '\0')
			continue;
		snprintf(one, sizeof(one), ",%s,", name);
		if (strstr(t->known, one) != NULL)
			continue;
		if (n++ > 0)
			strlcat(buf, ", ", size);
		strlcat(buf, name, size);
	}
	if (n > 0)
		strlcat(buf, n == 1 ? " is new" : " are new", size);
}

/*
 * ctrl-r: reads each disk again, and each image from its file. Each queue
 * is checked again on what is read (dt_queue_replay); when an operation no
 * longer fits, the user is asked first, as it goes with the operations
 * after it (D18). A disk that cannot be read stays as it was read before,
 * with its queue, which Apply refuses.
 */
static void
reread(struct tui *t)
{
	struct dt_disk *old = NULL, *oldpv = NULL, *d;
	struct dt_queue *oldq = NULL;
	char why[256], q[800], first[512] = "", unread[256] = "", added[128];
	const char *w;
	int k, n = t->ndisks, kept, lost = 0, nunread = 0, kfirst = 0, nq = 0;
	size_t len;

	if ((old = reallocarray(NULL, n, sizeof(*old))) == NULL ||
	    (oldpv = reallocarray(NULL, n, sizeof(*oldpv))) == NULL ||
	    (oldq = reallocarray(NULL, n, sizeof(*oldq))) == NULL ||
	    (d = malloc(sizeof(*d))) == NULL) {
		free(old);
		free(oldpv);
		free(oldq);
		message(t, 1, "%s", "out of memory");
		return;
	}
	memcpy(old, t->disks, n * sizeof(*old));
	memcpy(oldpv, t->pv, n * sizeof(*oldpv));
	memcpy(oldq, t->q, n * sizeof(*oldq));
	for (k = 0; k < n; k++) {
		/* An unplugged disk waits for the watcher (D21). */
		if (old[k].unplugged)
			continue;
		if ((old[k].image ? read_image(&old[k], d, why, sizeof(why)) :
		    read_disk(old[k].name, d, why, sizeof(why))) == -1) {
			/* "gone.img: No such file": the name shows already. */
			len = strlen(old[k].name);
			w = strncmp(why, old[k].name, len) == 0 &&
			    strncmp(why + len, ": ", 2) == 0 ? why + len + 2 : why;
			dt_strlcpy(t->disks[k].unread, w,
			    sizeof(t->disks[k].unread));
			len = strlen(unread);
			snprintf(unread + len, sizeof(unread) - len, "%s%s",
			    nunread++ > 0 ? ", " : "", base(old[k].name));
			continue;
		}
		t->disks[k] = *d;
	}
	/* Then the queues: a copy from another disk finds it read again. */
	for (k = 0; k < n; k++) {
		if (t->disks[k].unread[0] != '\0' || t->disks[k].unplugged)
			continue;
		if (t->q[k].n == 0) {
			t->pv[k] = t->disks[k];
			continue;
		}
		kept = dt_queue_replay(&t->q[k], &t->disks[k], &t->pv[k], why,
		    sizeof(why));
		if (kept == oldq[k].n)
			continue;
		if (lost == 0) {
			kfirst = k;
			snprintf(first, sizeof(first), "\"%s\" on %s: %s",
			    oldq[k].op[kept].text, base(old[k].name), why);
		}
		lost += oldq[k].n - kept;
		nq++;
	}
	if (lost > 0) {
		snprintf(q, sizeof(q), "On the disks as they are now, %d "
		    "operation%s of the queue no longer fit%s. The first is "
		    "%s. Read the disks again, and take %s out of the queue?",
		    lost, lost == 1 ? "" : "s", lost == 1 ? "s" : "", first,
		    lost == 1 ? "it" : "them");
		if (!ask(t, "read the disks again", q)) {
			memcpy(t->disks, old, n * sizeof(*old));
			memcpy(t->pv, oldpv, n * sizeof(*oldpv));
			memcpy(t->q, oldq, n * sizeof(*oldq));
			rebase(t);
			message(t, 0, "%s", "the disks were not read again");
			goto out;
		}
	}
	t->now = t->now && t->disks[t->cur].unread[0] == '\0';
	load_rows(t);
	/* With the watcher, new disks have their tabs already. */
	if (t->watch == -1)
		new_disks(t, added, sizeof(added));
	else
		added[0] = '\0';
	if (lost > 0)
		message(t, 1, "read the disks again; %d out of the queue%s%s",
		    lost, nq > 1 ? "s" : " of ", nq > 1 ? "" :
		    base(t->disks[kfirst].name));
	else if (nunread > 0)
		message(t, 1, "read the disks again; %s cannot be read",
		    unread);
	else
		message(t, 0, "%s", "read the disks again");
	if (added[0] != '\0') {
		len = strlen(t->msg);
		snprintf(t->msg + len, sizeof(t->msg) - len, "; %s: start "
		    "disktool again to see %s", added, strchr(added, ',') ?
		    "them" : "it");
	}
out:
	free(old);
	free(oldpv);
	free(oldq);
	free(d);
}

/* The tab of the disk name (not an image), or -1. */
static int
tab_of(const struct tui *t, const char *name)
{
	int k;

	for (k = 0; k < t->ndisks; k++)
		if (!t->disks[k].image &&
		    strcmp(base(t->disks[k].name), name) == 0)
			return k;
	return -1;
}

/* "SanDisk Cruzer Blade, 14.9G, a GPT with 1 entry", for the notice. */
static void
describe(const struct dt_disk *d, char *buf, size_t size)
{
	char model[64], hs[16], tab[64];
	size_t len;

	dt_strlcpy(model, d->packname, sizeof(model));
	len = strlen(model);
	while (len > 0 && model[len - 1] == ' ')
		model[--len] = '\0';
	if (strcmp(model, "fictitious") == 0)
		model[0] = '\0';
	dt_human(d->nsect * d->secsize, hs, sizeof(hs));
	if (d->table == DT_TAB_NONE)
		snprintf(tab, sizeof(tab), "%s", d->haslabel ?
		    "no table, a disklabel" : "no table");
	else
		snprintf(tab, sizeof(tab), "%s with %d entr%s",
		    d->table == DT_TAB_GPT ? "a GPT" : "an MBR", d->nouter,
		    d->nouter == 1 ? "y" : "ies");
	snprintf(buf, size, "%s%s%s, %s", model, model[0] != '\0' ? ", " : "",
	    hs, tab);
}

/*
 * Disk k came back while its tab was unplugged (D21, D26). The same disk
 * (its DUID): read again, and its queue checked again, with a question
 * before operations go (D18). A different disk: a question before the
 * queue of the old one goes; no keeps it, and the new disk waits.
 */
static void
disk_back(struct tui *t, int k, const struct dt_dname *e, struct dt_disk *d,
    char *line, size_t lsize)
{
	struct dt_disk *old = NULL, *oldpv = NULL;
	struct dt_queue *oldq = NULL;
	char why[256], q[800];
	const char *name = base(t->disks[k].name);
	int kept, n = t->q[k].n;

	/*
	 * The DUID of the label as read now: hw.disknames shows none until
	 * the kernel reads the label, which can be after the list came.
	 */
	(void)e;
	line[0] = '\0';
	if (d->duid[0] == '\0' || strcmp(d->duid, t->disks[k].duid) != 0) {
		/* Asked once: the answer stays for that disk. */
		if (strcmp(t->disks[k].waits, d->duid[0] != '\0' ? d->duid :
		    "-") == 0)
			return;
		snprintf(q, sizeof(q), "%s is a different disk now (DUID %s; "
		    "the queue is for %s). Take out the queue of the old disk "
		    "(%d operation%s), and show the new disk?", name,
		    d->duid[0] != '\0' ? d->duid : "none",
		    t->disks[k].duid[0] != '\0' ? t->disks[k].duid : "none",
		    n, n == 1 ? "" : "s");
		if (!ask(t, "a different disk", q)) {
			dt_strlcpy(t->disks[k].waits, d->duid[0] != '\0' ?
			    d->duid : "-", sizeof(t->disks[k].waits));
			snprintf(line, lsize, "%s: the queue of the old disk "
			    "stays. The new disk shows when that queue is empty "
			    "(u undoes it).", name);
			return;
		}
		t->disks[k] = *d;
		t->pv[k] = *d;
		queue_reset(t, k);
		t->sel[k] = t->top[k] = 0;
		snprintf(line, lsize, "%s: the queue of the old disk is out, "
		    "and the new disk is shown.", name);
		return;
	}
	if ((old = malloc(sizeof(*old))) == NULL ||
	    (oldpv = malloc(sizeof(*oldpv))) == NULL ||
	    (oldq = malloc(sizeof(*oldq))) == NULL) {
		free(old);
		free(oldpv);
		snprintf(line, lsize, "%s is back, but disktool is out of "
		    "memory.", name);
		return;
	}
	*old = t->disks[k];
	*oldpv = t->pv[k];
	*oldq = t->q[k];
	t->disks[k] = *d;
	kept = dt_queue_replay(&t->q[k], &t->disks[k], &t->pv[k], why,
	    sizeof(why));
	if (kept < n) {
		snprintf(q, sizeof(q), "%s is back, but %d operation%s of its "
		    "queue no longer fit%s. The first is \"%s\": %s. Take %s out "
		    "of the queue?", name, n - kept, n - kept == 1 ? "" : "s",
		    n - kept == 1 ? "s" : "", oldq->op[kept].text, why,
		    n - kept == 1 ? "it" : "them");
		if (!ask(t, "disk back", q)) {
			t->disks[k] = *old;
			t->pv[k] = *oldpv;
			t->q[k] = *oldq;
			t->disks[k].unplugged = t->pv[k].unplugged = 0;
			dt_strlcpy(t->disks[k].unread, "back, but its queue does "
			    "not fit: ctrl-r checks it again",
			    sizeof(t->disks[k].unread));
			dt_strlcpy(t->pv[k].unread, t->disks[k].unread,
			    sizeof(t->pv[k].unread));
			rebase(t);
			snprintf(line, lsize, "%s is back. Its queue stays as it "
			    "was, and Apply refuses it until ctrl-r.", name);
			goto out;
		}
	}
	snprintf(line, lsize, "%s is back: the same disk. Its queue was "
	    "checked again%s.", name, kept < n ? ", and what no longer fits "
	    "is out" : "");
out:
	free(old);
	free(oldpv);
	free(oldq);
}

/*
 * The watcher's list changed: tabs for disks that came (D21), and the
 * selected tab is the last new one (D24); tabs that close, or stay as
 * "unplugged" with their queue; disks that came back. One pop-up tells
 * what happened.
 */
static void
disks_changed(struct tui *t, const char *list)
{
	struct dt_dname now[64];
	struct dt_disk *d;
	char lines[32][DT_INFOLEN], why[256], desc[256], one[40];
	const char *title, *name;
	int i, k, n, nl = 0, shown = -1, kinds = 0, nq;

	n = dt_dnames_parse(list, now, NELEM(now));
	if ((d = malloc(sizeof(*d))) == NULL)
		return;
	t->msg[0] = '\0';	/* the status line shows what is now */
	/* Disks that went away. */
	for (k = 0; k < t->ndisks && nl < NELEM(lines); k++) {
		name = base(t->disks[k].name);
		if (t->disks[k].image || t->disks[k].unplugged ||
		    dt_dnames_find(now, n, name) != -1)
			continue;
		kinds |= 2;
		if (t->q[k].n == 0 && t->ndisks > 1) {
			snprintf(lines[nl++], DT_INFOLEN, "%s was unplugged: its "
			    "tab is closed.", name);
			drop_disk(t, k);
			k--;
			continue;
		}
		nq = t->q[k].n;
		t->disks[k].unplugged = t->pv[k].unplugged = 1;
		t->disks[k].waits[0] = '\0';
		snprintf(lines[nl++], DT_INFOLEN, "%s was unplugged. Its queue "
		    "(%d operation%s) stays, and Apply refuses it until the disk "
		    "is back.", name, nq, nq == 1 ? "" : "s");
	}
	/* Disks that came, or came back. */
	for (i = 0; i < n && nl < NELEM(lines); i++) {
		k = tab_of(t, now[i].name);
		if (k >= 0 && !t->disks[k].unplugged)
			continue;
		memset(d, 0, sizeof(*d));
		if (read_disk(now[i].name, d, why, sizeof(why)) == -1) {
			if (k >= 0)
				continue;
			dt_strlcpy(d->name, now[i].name, sizeof(d->name));
			dt_strlcpy(d->unread, why, sizeof(d->unread));
		}
		if (k >= 0) {
			kinds |= 4;
			disk_back(t, k, &now[i], d, lines[nl], DT_INFOLEN);
			if (lines[nl][0] != '\0')
				nl++;
			continue;
		}
		if (add_disk(t, d) == -1) {
			snprintf(lines[nl++], DT_INFOLEN, "%s came, but disktool "
			    "is out of memory.", now[i].name);
			continue;
		}
		kinds |= 1;
		shown = t->ndisks - 1;
		if (d->unread[0] != '\0') {
			snprintf(lines[nl++], DT_INFOLEN, "%s came, but it cannot "
			    "be read (%s). ctrl-r reads it again.", now[i].name,
			    d->unread);
			continue;
		}
		describe(d, desc, sizeof(desc));
		snprintf(lines[nl++], DT_INFOLEN, "%s%s %s: %s. It has its own "
		    "tab now. Nothing is written to it.", d->isvol ?
		    "softraid volume " : "", now[i].name, d->isvol ||
		    strncmp(now[i].name, "vnd", 3) == 0 ? "was attached" :
		    "was plugged in", desc);
	}
	free(d);
	/* The names of the disks there are now: ctrl-r tells of no new one. */
	dt_strlcpy(t->known, ",", sizeof(t->known));
	for (i = 0; i < n; i++) {
		snprintf(one, sizeof(one), "%s,", now[i].name);
		strlcat(t->known, one, sizeof(t->known));
	}
	if (shown >= 0) {
		t->cur = shown;
		t->now = 0;
	}
	load_rows(t);
	if (nl == 0)
		return;
	title = kinds == 1 ? "new disk" : kinds == 2 ? "disk unplugged" :
	    kinds == 4 ? "disk back" : "disks";
	(void)dialogue(t, title, lines, nl, NULL);
}

/*
 * An unplugged disk whose queue is empty now (it was undone): the disk
 * that has its name now shows, or else its tab closes.
 */
static void
settle_unplugged(struct tui *t)
{
	struct dt_dname now[64];
	struct dt_disk *d;
	char why[256];
	const char *name;
	int k, n;

	for (k = 0; k < t->ndisks; k++)
		if (t->disks[k].unplugged && t->q[k].n == 0)
			break;
	if (k == t->ndisks || (d = malloc(sizeof(*d))) == NULL)
		return;
	n = dt_dnames_parse(t->last, now, NELEM(now));
	for (k = 0; k < t->ndisks; k++) {
		if (!t->disks[k].unplugged || t->q[k].n != 0)
			continue;
		name = base(t->disks[k].name);
		if (dt_dnames_find(now, n, name) != -1 &&
		    read_disk(name, d, why, sizeof(why)) == 0) {
			t->disks[k] = *d;
			t->pv[k] = *d;
			queue_reset(t, k);
			t->sel[k] = t->top[k] = 0;
			message(t, 0, "%s: its queue is empty, so the disk that "
			    "is there now shows", name);
		} else if (t->ndisks > 1) {
			message(t, 0, "%s is unplugged and its queue is empty: "
			    "its tab is closed", name);
			drop_disk(t, k);
			k--;
		}
	}
	free(d);
	load_rows(t);
}

/* Reads the watcher's pipe; its first list is where the screen starts. */
static void
watch_poll(struct tui *t)
{
	char list[1024];
	int r;

	if ((r = dt_watch_read(t->watch, list, sizeof(list))) == -1) {
		close(t->watch);
		t->watch = -1;
		return;
	}
	if (r == 1) {
		if (!t->based) {
			t->based = 1;
			dt_strlcpy(t->last, list, sizeof(t->last));
		} else if (strcmp(list, t->last) != 0) {
			dt_strlcpy(t->last, list, sizeof(t->last));
			disks_changed(t, list);
		}
	}
	if (t->based)
		settle_unplugged(t);
}

/*
 * Runs the queue of the current disk: the user types the name of the disk
 * first. The steps print on the terminal, out of curses; then the disk is
 * read again and the queue is empty.
 */
static void
run_queue(struct tui *t)
{
	struct dt_disk *d = &t->disks[t->cur];
	struct dt_queue *q = &t->q[t->cur];
	struct dt_run run;
	struct field f[1];
	const char *name;
	char err[512] = "", about[256], added[128] = "", dname[256];
	int c, done, n = q->n, rc, i, sr = 0, flushed = 0;

	for (i = 0; i < q->n; i++)
		if (q->op[i].kind == DT_OP_SOFTRAID ||
		    q->op[i].kind == DT_OP_ATTACH ||
		    q->op[i].kind == DT_OP_DETACH)
			sr = 1;
	if (dt_apply_check(d, q, err, sizeof(err)) == -1) {
		message(t, 1, "%s", err);
		return;
	}
	name = d->image ? base(d->name) : d->name;
	snprintf(about, sizeof(about), "Type %s to write the queue (%d "
	    "operation%s) to it.", name, n, n == 1 ? "" : "s");
	field_text(&f[0], "disk", "");
	err[0] = '\0';
	for (;;) {
		t->ok = "apply";
		rc = form(t, "apply", about, f, 1, err[0] ? err : NULL);
		t->ok = NULL;
		if (!rc) {
			message(t, 0, "%s", "nothing is written");
			return;
		}
		if (strcmp(f[0].val, name) == 0)
			break;
		snprintf(err, sizeof(err), "that is not %s", name);
	}
	/*
	 * A disk that came while the screen runs: the flusher has it for
	 * this Apply only, so that it can go away after (D21).
	 */
	dt_strlcpy(dname, d->name, sizeof(dname));
	if (!d->image && (flushed = dt_flusher_add(dname, err,
	    sizeof(err))) == -1) {
		message(t, 1, "no Apply: %s", err);
		return;
	}
	dt_run_init(&run, d);
	dt_tui_stop();
	printf("\n");
	done = dt_apply(&run, d, q);
	if (flushed == 1)
		dt_flusher_drop(dname);
	printf("\nPress Enter to go back to the screen. ");
	fflush(stdout);
	while ((c = getchar()) != EOF && c != '\n')
		;
	refresh();
	/* Apply writes only after the backup: with none, the queue stays. */
	if (run.dir[0] == '\0') {
		message(t, 1, "%s", "Apply stopped before it wrote: the queue "
		    "stays");
		return;
	}
	queue_reset(t, t->cur);
	t->pv[t->cur] = *d;
	t->now = 0;
	/* d goes stale here: the array of disks can move. */
	if (sr)
		refresh_volumes(t, added, sizeof(added));
	load_rows(t);
	if (added[0] != '\0')
		message(t, done != n, "%s; the new volume is on the screen "
		    "(tab): %s", done == n ? "applied" : "Apply stopped", added);
	/* A backup folder of a disk is some 55 characters long. */
	else if (done == n)
		message(t, 0, "applied; backup: %s", run.dir);
	else
		message(t, 1, "Apply stopped; backup: %s", run.dir);
}

/* Apply: shows the steps; y runs them, once the user types the name. */
static void
act_apply(struct tui *t)
{
	static char lines[DT_MAXOPS * 10 + 64][DT_INFOLEN];
	static char steps[64][DT_INFOLEN];
	struct dt_queue *q = &t->q[t->cur];
	struct dt_disk *cur, *prev;
	struct dt_op op;
	char err[256];
	int i, k, n = 0, ns, max = NELEM(lines);

	if (q->n == 0) {
		message(t, 1, "%s", "the queue is empty");
		return;
	}
	if (t->disks[t->cur].unplugged) {
		message(t, 1, "no Apply: %s is unplugged",
		    base(t->disks[t->cur].name));
		return;
	}
	if (t->disks[t->cur].unread[0] != '\0') {
		message(t, 1, "no Apply: %s cannot be read (%s)",
		    base(t->disks[t->cur].name), t->disks[t->cur].unread);
		return;
	}
	if ((cur = malloc(sizeof(*cur))) == NULL ||
	    (prev = malloc(sizeof(*prev))) == NULL) {
		free(cur);
		message(t, 1, "%s", "out of memory");
		return;
	}
	snprintf(lines[n++], DT_INFOLEN, "Apply runs these steps when you "
	    "press y and type the name of the disk.");
	snprintf(lines[n++], DT_INFOLEN, "%s", "");
	snprintf(lines[n++], DT_INFOLEN, "Before it writes, Apply saves the "
	    "tables of %s in %s.", t->disks[t->cur].name,
	    t->disks[t->cur].image ? "a folder next to the image" :
	    "/var/backups/disktool/");
	*cur = t->disks[t->cur];
	dt_disk_check(cur);
	for (i = 0; i < q->n && n < max; i++) {
		*prev = *cur;
		op = q->op[i];
		if (dt_op_apply(cur, &op, err, sizeof(err)) == -1)
			break;
		ns = dt_op_steps(prev, cur, &op, steps, NELEM(steps));
		if (n < max)
			snprintf(lines[n++], DT_INFOLEN, "%s", "");
		if (n < max)
			snprintf(lines[n++], DT_INFOLEN, "%d. %s", i + 1,
			    op.text);
		for (k = 0; k < ns && n < max; k++)
			snprintf(lines[n++], DT_INFOLEN, "   %s", steps[k]);
	}
	free(cur);
	free(prev);
	if (dialogue(t, "apply: the steps", lines, n, "apply"))
		run_queue(t);
}

static int
quit(struct tui *t)
{
	char q[256];
	int i, n = 0;

	for (i = 0; i < t->ndisks; i++)
		n += t->q[i].n;
	if (n == 0)
		return 1;
	snprintf(q, sizeof(q), "The queues have %d operation%s that %s not "
	    "applied. Quit, and lose %s? (w saves a queue.)", n, n == 1 ?
	    "" : "s", n == 1 ? "is" : "are", n == 1 ? "it" : "them");
	return ask(t, "quit", q);
}

void
dt_tui_start(void)
{
	initscr();
	cbreak();
	noecho();
	nonl();
	keypad(stdscr, TRUE);
	set_escdelay(25);
	curs_set(0);
}

void
dt_tui_stop(void)
{
	endwin();
}

/*
 * Runs the screen on the disks, read already; dt_tui_start() came first.
 * Returns when the user quits.
 */
int
dt_tui(struct dt_disk *disks, int ndisks, int watch)
{
	struct tui t;
	int ch, i, *sel;

	memset(&t, 0, sizeof(t));
	/* Its own copy: a new softraid volume adds a disk (add_disk). */
	if ((t.disks = reallocarray(NULL, ndisks, sizeof(*disks))) == NULL) {
		endwin();
		return -1;
	}
	memcpy(t.disks, disks, ndisks * sizeof(*disks));
	t.ndisks = ndisks;
	if ((t.sel = calloc(ndisks, sizeof(int))) == NULL ||
	    (t.top = calloc(ndisks, sizeof(int))) == NULL ||
	    (t.pv = calloc(ndisks, sizeof(*t.pv))) == NULL ||
	    (t.q = calloc(ndisks, sizeof(*t.q))) == NULL) {
		endwin();
		return -1;
	}
	for (i = 0; i < ndisks; i++) {
		queue_reset(&t, i);
		t.pv[i] = t.disks[i];
	}
	disk_names(t.known, sizeof(t.known));
	t.watch = watch;
	if (has_colors() && getenv("NO_COLOR") == NULL) {
		t.colours = 1;
		start_color();
		use_default_colors();
		init_pair(P_SEL, COLOR_BLACK, COLOR_CYAN);
		init_pair(P_SEGA, COLOR_WHITE, COLOR_BLUE);
		init_pair(P_SEGB, COLOR_BLACK, COLOR_GREEN);
		init_pair(P_SEGBAD, COLOR_WHITE, COLOR_RED);
		init_pair(P_BAD, COLOR_RED, -1);
	}
	load_rows(&t);
	for (;;) {
		if (t.watch != -1)
			watch_poll(&t);
		draw(&t);
		sel = &t.sel[t.cur];
		/* With the watcher, a look at its pipe four times a second. */
		if (t.watch != -1)
			timeout(250);
		ch = getch();
		timeout(-1);
		if (ch == ERR)
			continue;
		if (COLS < MINCOLS || LINES < MINLINES) {
			if (ch == 'q')
				break;
			continue;
		}
		if (ch != KEY_RESIZE)
			t.msg[0] = '\0';
		switch (ch) {
		case KEY_UP: case 'k':
			if (*sel > 0)
				(*sel)--;
			break;
		case KEY_DOWN: case 'j':
			if (*sel < t.nrows - 1)
				(*sel)++;
			break;
		case KEY_PPAGE:
			*sel -= table_height() - 1;
			if (*sel < 0)
				*sel = 0;
			break;
		case KEY_NPAGE:
			*sel += table_height() - 1;
			if (*sel > t.nrows - 1)
				*sel = t.nrows - 1;
			break;
		case KEY_HOME:
			*sel = 0;
			break;
		case KEY_END:
			*sel = t.nrows - 1;
			break;
		case '\t': case KEY_RIGHT: case 'l':
			next_disk(&t, 1);
			break;
		case KEY_BTAB: case KEY_LEFT: case 'h':
			next_disk(&t, -1);
			break;
		case '\n': case '\r': case KEY_ENTER: case 'i':
			info(&t);
			break;
		case 'n':
			if (editable(&t))
				act_new(&t);
			break;
		case 'd':
			if (editable(&t))
				act_delete(&t);
			break;
		case 'f':
			if (editable(&t))
				act_format(&t);
			break;
		case 'c':
			if (editable(&t))
				act_check(&t);
			break;
		case 'e':
			if (editable(&t))
				act_relabel(&t);
			break;
		case 'o':
			act_now(&t);
			break;
		case 't':
			if (editable(&t))
				act_type(&t);
			break;
		case 'L':
			if (editable(&t))
				act_find(&t);
			break;
		case 'm':
			if (editable(&t))
				act_mount(&t);
			break;
		case 'r':
			if (editable(&t))
				act_resize(&t);
			break;
		case 'v':
			if (editable(&t))
				act_move(&t);
			break;
		case 'y':
			if (editable(&t))
				act_copy(&t);
			break;
		case 's':
			if (editable(&t))
				act_softraid(&t);
			break;
		case 'u':
			if (editable(&t))
				undo(&t);
			break;
		case 'p':
			t.now = !t.now;
			load_rows(&t);
			message(&t, 0, "%s", t.now ? "the disk as it is now" :
			    "the preview: the disk after the queue");
			break;
		case 'w':
			act_save(&t);
			break;
		case 'a':
			act_apply(&t);
			break;
		case '?':
			help(&t);
			break;
		case CTRL('l'):
			clearok(curscr, TRUE);
			break;
		case CTRL('r'):
			reread(&t);
			break;
		case 'q':
			if (quit(&t))
				goto out;
			break;
		default:
			break;
		}
	}
out:
	endwin();
	free(t.sel);
	free(t.top);
	free(t.pv);
	free(t.q);
	free(t.disks);
	return 0;
}
