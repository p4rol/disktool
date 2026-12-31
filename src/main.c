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
 * main.c: the command line. disktool opens every disk and image first.
 * show and apply -n then pledge "stdio": all reading and parsing runs
 * with no access to files.
 *
 * Apply and restore write. They ask for the disk's name first, then
 * unveil only what they need: the disk devices, the filesystem programs
 * in /sbin (and e2fsck and resize2fs, if the e2fsprogs package is there),
 * the backup folder and fstab. The screen can apply too: it unveils the
 * same paths for each of its disks before it reads them, with the current
 * folder and /tmp to save a queue, and adds "tty".
 */
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/sysctl.h>

#include <err.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "disktool.h"

static void
usage(void)
{
	fprintf(stderr,
	    "usage: disktool [-S sector-size] [-f image] [disk ...]\n"
	    "       disktool show [-v] [-S sector-size] [-f image] "
	    "[disk ...]\n"
	    "       disktool apply [-n] [-S sector-size] {-f image | disk} "
	    "FILE\n"
	    "       disktool restore DIR [disk | image]\n"
	    "       disktool resume [-f image | disk] [finish | back]\n"
	    "       disktool find [-a] [-S sector-size] {-f image | disk}\n"
	    "       disktool -V\n");
	exit(2);
}

/* The disks of hw.disknames, without CD, RAM and floppy drives. */
static char **
all_disks(int *count)
{
	int mib[2] = { CTL_HW, HW_DISKNAMES };
	char *buf, *p, *name, *colon, **list = NULL, **nl;
	size_t len = 0;
	int n = 0;

	*count = 0;
	if (sysctl(mib, 2, NULL, &len, NULL, 0) == -1 || len == 0)
		return NULL;
	if ((buf = malloc(len + 1)) == NULL)
		err(1, NULL);
	if (sysctl(mib, 2, buf, &len, NULL, 0) == -1)
		err(1, "hw.disknames");
	buf[len] = '\0';
	for (p = buf; (name = strsep(&p, ",")) != NULL;) {
		if ((colon = strchr(name, ':')) != NULL)
			*colon = '\0';
		if (*name == '\0' || strncmp(name, "cd", 2) == 0 ||
		    strncmp(name, "rd", 2) == 0 || strncmp(name, "fd", 2) == 0)
			continue;
		if ((nl = reallocarray(list, n + 1, sizeof(*list))) == NULL)
			err(1, NULL);
		list = nl;
		if ((list[n++] = strdup(name)) == NULL)
			err(1, NULL);
	}
	free(buf);
	*count = n;
	return list;
}

/* The DUIDs of hw.disknames, for duid (before pledge). */
static void
read_duids(void)
{
	int mib[2] = { CTL_HW, HW_DISKNAMES };
	char buf[4096];
	size_t len = sizeof(buf) - 1;

	if (sysctl(mib, 2, buf, &len, NULL, 0) == -1)
		return;
	buf[len] = '\0';
	dt_set_duids(buf);
}

struct sources {
	struct dt_src	*src;
	int		 n;
	int		 all;		/* no disk named: all disks (D25) */
	struct dt_uses	 uses;
	int		 status;
};

static int	tui_unveil(const struct sources *);

/* The journal of a move on source s: one for all disks, one per image. */
static void
journal_of(const struct dt_src *src, char *buf, size_t size)
{
	struct dt_disk *d;
	struct dt_run run;

	if ((d = calloc(1, sizeof(*d))) == NULL)
		err(1, NULL);
	dt_strlcpy(d->name, src->name, sizeof(d->name));
	d->image = src->image;
	dt_run_init(&run, d);
	dt_strlcpy(buf, run.journal, size);
	free(d);
}

/*
 * The flusher of write caches, before pledge(2), which allows no
 * DIOCCACHESYNC: for disk, or for the disks of s.
 */
static int
start_flusher(const char *disk, const char *journal)
{
	const char *names[1];
	char ebuf[256];

	names[0] = disk;
	if (dt_flusher_start(names, 1, journal, ebuf, sizeof(ebuf)) == -1) {
		warnx("%s", ebuf);
		return -1;
	}
	return 0;
}

static int
start_flushers(const struct sources *s, const char *journal)
{
	const char **names;
	char ebuf[256];
	int i, n = 0, rc;

	if ((names = calloc(s->n, sizeof(*names))) == NULL)
		err(1, NULL);
	for (i = 0; i < s->n; i++)
		if (!s->src[i].image)
			names[n++] = s->src[i].name;
	rc = dt_flusher_start(names, n, journal, ebuf, sizeof(ebuf));
	if (rc == -1)
		warnx("%s", ebuf);
	free(names);
	return rc;
}

/* Has the queue text a move or a copy? */
static int
has_move(const char *text)
{
	const char *p = text;

	while (p != NULL && *p != '\0') {
		p += strspn(p, " \t");
		if ((strncmp(p, "move", 4) == 0 || strncmp(p, "copy", 4) ==
		    0) && (p[4] == ' ' || p[4] == '\t'))
			return 1;
		if ((p = strchr(p, '\n')) != NULL)
			p++;
	}
	return 0;
}

/*
 * Is a move stopped, on a disk or on one of the images of s? Then it
 * prints which part of the disk holds what, and returns 1.
 */
static int
stopped_move(const struct sources *s, const char *why)
{
	static char lines[16][DT_INFOLEN];
	struct dt_journal j;
	char path[1024], ebuf[512];
	int i, k, n, rc, disks = 0;

	for (i = 0; i < s->n; i++) {
		if (!s->src[i].image && disks++ > 0)
			continue;
		journal_of(&s->src[i], path, sizeof(path));
		if ((rc = dt_journal_read(path, &j, 0, ebuf,
		    sizeof(ebuf))) == 0)
			continue;
		if (rc == -1) {
			warnx("%s", ebuf);
			return 1;
		}
		n = dt_journal_where(&j, lines, 16);
		fprintf(stderr, "disktool: a move was stopped (%s):\n", path);
		for (k = 0; k < n; k++)
			fprintf(stderr, "  %s\n", lines[k]);
		fprintf(stderr, "disktool: %s; first run \"disktool resume%s%s "
		    "finish\" or \"... back\"\n", why, j.image ? " -f " : "",
		    j.image ? j.disk : "");
		return 1;
	}
	return 0;
}

/*
 * Parses -f, -S, -v, and -n or -a (nflag), and opens the disks and images.
 * With no disk and no image: every disk of the system. With one, or with
 * file (then the last argument is a FILE), there must be one disk or
 * image.
 */
static void
open_sources(int argc, char *argv[], const char *opts, int *verbose,
    int *nflag, char **file, int one, struct sources *s)
{
	const char *errstr;
	char **images = NULL, **names, **nl, errbuf[512];
	uint32_t secsize = 0;
	int ch, i, nimages = 0, nnames;

	memset(s, 0, sizeof(*s));
	while ((ch = getopt(argc, argv, opts)) != -1) {
		switch (ch) {
		case 'f':
			nl = reallocarray(images, nimages + 1, sizeof(*images));
			if (nl == NULL)
				err(1, NULL);
			images = nl;
			images[nimages++] = optarg;
			break;
		case 'S':
			secsize = (uint32_t)strtonum(optarg, 512, 65536,
			    &errstr);
			if (errstr != NULL)
				errx(2, "sector size %s is %s", optarg, errstr);
			break;
		case 'v':
			*verbose = 1;
			break;
		case 'n':
		case 'a':
			*nflag = 1;
			break;
		default:
			usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (file != NULL) {
		if (argc < 1)
			usage();
		*file = argv[--argc];
		if (argc + nimages != 1)
			usage();
	}
	if (one && argc + nimages != 1)
		usage();
	names = argv;
	nnames = argc;
	if (nnames == 0 && nimages == 0) {
		names = all_disks(&nnames);
		s->all = 1;
	}
	if (nnames > 0) {
		dt_bio_start();		/* before pledge(2) */
		dt_uses_load(&s->uses);
	}

	if ((s->src = calloc(nnames + nimages + 1, sizeof(*s->src))) == NULL)
		err(1, NULL);
	for (i = 0; i < nnames; i++) {
		if (dt_open_disk(names[i], &s->src[s->n], errbuf,
		    sizeof(errbuf)) == -1) {
			warnx("%s", errbuf);
			s->status = 1;
		} else
			s->n++;
	}
	for (i = 0; i < nimages; i++) {
		if (dt_open_image(images[i], secsize, &s->src[s->n], errbuf,
		    sizeof(errbuf)) == -1) {
			warnx("%s", errbuf);
			s->status = 1;
		} else
			s->n++;
	}
	free(images);
}

/* Reads, checks and closes source i into d. */
static int
read_source(struct sources *s, int i, struct dt_disk *d)
{
	int rc;

	rc = dt_disk_read(&s->src[i], d);
	if (rc == 0) {
		dt_uses_apply(&s->uses, d);
		dt_disk_check(d);
	}
	dt_close(&s->src[i]);
	return rc;
}

static int
cmd_show(int argc, char *argv[])
{
	struct sources s;
	struct dt_disk *d;
	int i, verbose = 0, moved;

	open_sources(argc, argv, "f:S:v", &verbose, &verbose, NULL, 0, &s);
	moved = stopped_move(&s, "disktool changes nothing until then");
	if (pledge("stdio", NULL) == -1)
		err(1, "pledge");

	if ((d = malloc(sizeof(*d))) == NULL)
		err(1, NULL);
	for (i = 0; i < s.n; i++) {
		if (i > 0)
			printf("\n");
		if (read_source(&s, i, d) == -1) {
			warnx("%s: cannot read sector 0", s.src[i].name);
			s.status = 1;
			continue;
		}
		dt_show(d, verbose);
	}
	free(d);
	free(s.src);
	dt_uses_free(&s.uses);
	return s.status != 0 || moved;
}

/* find: the quick search for lost partitions (Phase 13). */
static int
cmd_find(int argc, char *argv[])
{
	struct sources s;
	struct dt_disk *d, *m, *m2;
	struct dt_finds *fd;
	struct dt_found *f;
	struct dt_op op;
	char hs[16], hl[16], (*lines)[DT_INFOLEN], why[256];
	int i, k, n, verbose = 0, whole = 0;

	open_sources(argc, argv, "af:S:", &verbose, &whole, NULL, 1, &s);
	if (s.n != 1)
		return 1;
	if (pledge("stdio", NULL) == -1)
		err(1, "pledge");
	if ((d = malloc(sizeof(*d))) == NULL ||
	    (m = malloc(sizeof(*m))) == NULL ||
	    (m2 = malloc(sizeof(*m2))) == NULL ||
	    (fd = malloc(sizeof(*fd))) == NULL ||
	    (lines = calloc(129, sizeof(*lines))) == NULL)
		err(1, NULL);
	if (dt_disk_read(&s.src[0], d) == -1)
		errx(1, "%s: cannot read sector 0", s.src[0].name);
	dt_uses_apply(&s.uses, d);
	dt_disk_check(d);
	dt_uses_free(&s.uses);
	if (dt_find(&s.src[0], d, whole, NULL, NULL, fd) == -1)
		errx(1, "out of memory");
	dt_close(&s.src[0]);

	/*
	 * The lines of each find are for the disk after the lines of the finds
	 * above it, as the queue of a FILE runs them.
	 */
	*m = *d;
	dt_human(fd->looked * d->secsize, hl, sizeof(hl));
	printf("%s: %d found in %s, %s (%llu places read)\n", d->name,
	    fd->n + fd->more, whole ? "the whole disk" : "the free space", hl,
	    (unsigned long long)fd->places);
	for (i = 0; i < fd->n; i++) {
		f = &fd->f[i];
		dt_human(f->size * d->secsize, hs, sizeof(hs));
		printf("  %-10s sectors %llu to %llu (%s)", dt_found_name(f),
		    (unsigned long long)f->start,
		    (unsigned long long)(f->start + f->size - 1), hs);
		if (f->label[0] != '\0')
			printf(", label \"%s\"", f->label);
		if (f->text[0] != '\0')
			printf(", %s", f->text);
		printf("\n");
		if (dt_found_held(m, f)) {
			printf("      the lines above bring it back\n");
			continue;
		}
		if ((n = dt_recover_lines(m, fd, i, lines, 129)) == -1) {
			printf("      no recover: %s\n", lines[0]);
			continue;
		}
		*m2 = *m;
		for (k = 0; k < n; k++)
			if (dt_op_parse(lines[k], &op, why, sizeof(why)) != 1 ||
			    dt_op_apply(m2, &op, why, sizeof(why)) == -1)
				break;
		if (k < n) {
			printf("      no recover: %s\n", why);
			continue;
		}
		*m = *m2;
		for (k = 0; k < n; k++)
			printf("      %s\n", lines[k]);
	}
	if (fd->more > 0)
		printf("  and %d more\n", fd->more);
	free(lines);
	free(fd);
	free(m);
	free(m2);
	free(d);
	free(s.src);
	return 0;
}

static int
cmd_tui(int argc, char *argv[])
{
	struct sources s;
	struct dt_disk *disks;
	char **bad, jpath[1024];
	int i, n = 0, nbad = 0, verbose = 0, watch = -1;

	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
		errx(1, "the screen needs a terminal; for text, use "
		    "\"disktool show\"");
	open_sources(argc, argv, "f:S:", &verbose, &verbose, NULL, 0, &s);
	if (s.n == 0)
		errx(1, "no disk to show");
	read_duids();
	if (stopped_move(&s, "the screen does not start until then"))
		return 1;
	if ((disks = calloc(s.n, sizeof(*disks))) == NULL ||
	    (bad = calloc(s.n, sizeof(*bad))) == NULL)
		err(1, NULL);

	/*
	 * curses reads the terminfo file: start it before the pledge. The
	 * screen can save the queue (w), in the current folder and in /tmp
	 * only. Apply needs what lock_down() gives; the folder above the
	 * backups is open, so that the screen makes no folder just to look.
	 */
	for (i = 0; i < s.n; i++)
		if (!s.src[i].image) {
			journal_of(&s.src[i], jpath, sizeof(jpath));
			break;
		}
	if (i < s.n && start_flushers(&s, jpath) == -1)
		return 1;
	/* Disks that come and go: only when the screen shows all (D25). */
	if (s.all)
		watch = dt_watch_start(2);
	dt_tui_start();
	if (tui_unveil(&s) == -1) {
		dt_tui_stop();
		err(1, "unveil");
	}
	if (pledge("stdio tty rpath wpath cpath proc exec disklabel vminfo",
	    NULL) == -1) {
		dt_tui_stop();
		err(1, "pledge");
	}
	for (i = 0; i < s.n; i++) {
		if (read_source(&s, i, &disks[n]) == -1)
			bad[nbad++] = s.src[i].name;
		else
			n++;
	}
	dt_uses_free(&s.uses);
	if (n > 0 && dt_tui(disks, n, watch) == -1)
		s.status = 1;
	else if (n == 0)
		dt_tui_stop();
	for (i = 0; i < nbad; i++) {
		warnx("%s: cannot read sector 0", bad[i]);
		s.status = 1;
	}
	free(bad);
	free(disks);
	free(s.src);
	return s.status;
}

/* Reads FILE ("-": standard input) whole, before the pledge. */
static char *
read_file(const char *path)
{
	FILE *f;
	char *buf;
	size_t len = 0, n;
	const size_t max = 1024 * 1024;

	if (strcmp(path, "-") == 0)
		f = stdin;
	else if ((f = fopen(path, "r")) == NULL)
		err(1, "%s", path);
	if ((buf = malloc(max + 1)) == NULL)
		err(1, NULL);
	while ((n = fread(buf + len, 1, max - len, f)) > 0)
		len += n;
	if (ferror(f))
		err(1, "%s", path);
	if (len == max)
		errx(1, "%s is larger than 1 MB", path);
	buf[len] = '\0';
	if (f != stdin)
		fclose(f);
	return buf;
}

/*
 * Asks for the name of the disk (an image: its file name) on tty; only
 * that name goes on.
 */
static int
confirm(FILE *tty, const char *what, const char *name)
{
	char line[300];

	printf("\n%s %s? Type its name (%s) to go on; anything else stops: ",
	    what, name, name);
	fflush(stdout);
	if (fgets(line, sizeof(line), tty) == NULL)
		return 0;
	line[strcspn(line, "\n")] = '\0';
	return strcmp(line, name) == 0;
}

static const char *
base_name(const char *path)
{
	const char *p = strrchr(path, '/');

	return p != NULL && p[1] != '\0' ? p + 1 : path;
}

/*
 * The paths that writing needs, and nothing more: then pledge. The child
 * programs (newfs, fsck) start with no unveil and no pledge of their own.
 */
/* The folder of a file, made when it is not there (as a backup folder). */
static void
folder_of(const char *path, char *dir, size_t size)
{
	char *slash;

	dt_strlcpy(dir, path, size);
	if ((slash = strrchr(dir, '/')) == NULL)
		dt_strlcpy(dir, ".", size);
	else if (slash == dir)
		slash[1] = '\0';
	else
		*slash = '\0';
	if (mkdir(dir, 0700) == -1 && errno != EEXIST && errno != EACCES)
		err(1, "%s", dir);
}

static void
lock_down(const struct dt_run *r, const char *extra, char *const *reads,
    const struct dt_queue *q)
{
	char tmp[PATH_MAX + 16], jdir[PATH_MAX];
	int i;

	snprintf(tmp, sizeof(tmp), "%s.disktool", r->fstab);
	(void)dt_e2fsck();	/* before unveil hides /usr/local */
	(void)dt_resize2fs();
	(void)dt_e2label();
	(void)dt_fatlabel();
	(void)dt_tune2fs();
	(void)dt_mlabel();
	/* unveil(2) covers what is in a folder only when it exists. */
	if (mkdir(r->backups, 0700) == -1 && errno != EEXIST)
		err(1, "%s", r->backups);
	folder_of(r->journal, jdir, sizeof(jdir));
	for (i = 0; reads != NULL && reads[i] != NULL; i++)
		if (unveil(reads[i], "r") == -1)
			err(1, "unveil");
	/* auto fstab=FILE: a new file (dt_apply_check found its folder). */
	for (i = 0; q != NULL && i < q->n; i++)
		if (q->op[i].kind == DT_OP_AUTO &&
		    q->op[i].fstabfile[0] != '\0' &&
		    unveil(q->op[i].fstabfile, "rwc") == -1)
			err(1, "unveil %s", q->op[i].fstabfile);
	/* installboot: its program, and /tmp for the mount of a. */
	if (unveil("/usr/mdec", "r") == -1 ||
	    unveil("/usr/sbin/installboot", "x") == -1 ||
	    unveil("/tmp", "rwc") == -1)
		err(1, "unveil");
	if (unveil(jdir, "rwc") == -1 ||
	    unveil("/dev", "rw") == -1 || unveil("/sbin", "x") == -1 ||
	    unveil("/etc/fstab", "r") == -1 ||
	    (dt_e2fsck() != NULL && unveil(dt_e2fsck(), "x") == -1) ||
	    (dt_resize2fs() != NULL && unveil(dt_resize2fs(), "x") == -1) ||
	    (dt_e2label() != NULL && unveil(dt_e2label(), "x") == -1) ||
	    (dt_fatlabel() != NULL && unveil(dt_fatlabel(), "x") == -1) ||
	    (dt_tune2fs() != NULL && unveil(dt_tune2fs(), "x") == -1) ||
	    (dt_mlabel() != NULL && unveil(dt_mlabel(), "x") == -1) ||
	    unveil(r->backups, "rwc") == -1 ||
	    unveil(r->fstab, "rwc") == -1 || unveil(tmp, "rwc") == -1 ||
	    (r->target[0] == '/' && strncmp(r->target, "/dev/", 5) != 0 &&
	    unveil(r->target, "rw") == -1) ||
	    (extra != NULL && unveil(extra, "r") == -1) ||
	    unveil(NULL, NULL) == -1)
		err(1, "unveil");
	if (pledge("stdio rpath wpath cpath proc exec disklabel vminfo",
	    NULL) == -1)
		err(1, "pledge");
}

/* The paths that the screen needs, for Apply of any of the sources. */
static int
tui_unveil(const struct sources *s)
{
	struct dt_disk *d;
	struct dt_run run;
	char tmp[PATH_MAX + 16], *slash;
	int i;

	if ((d = calloc(1, sizeof(*d))) == NULL)
		return -1;
	(void)dt_e2fsck();	/* before unveil hides /usr/local */
	(void)dt_resize2fs();
	(void)dt_e2label();
	(void)dt_fatlabel();
	(void)dt_tune2fs();
	(void)dt_mlabel();
	/*
	 * installboot "rx", not "x": the check of Apply (boot_files) runs
	 * after this unveil, and access(2) fails on a path that is "x" only.
	 */
	if (unveil(".", "wc") == -1 || unveil("/tmp", "rwc") == -1 ||
	    unveil("/usr/mdec", "r") == -1 ||
	    unveil("/usr/sbin/installboot", "rx") == -1 ||
	    unveil("/dev", "rw") == -1 || unveil("/sbin", "x") == -1 ||
	    unveil("/etc/fstab", "r") == -1 ||
	    (dt_e2fsck() != NULL && unveil(dt_e2fsck(), "x") == -1) ||
	    (dt_resize2fs() != NULL && unveil(dt_resize2fs(), "x") == -1) ||
	    (dt_e2label() != NULL && unveil(dt_e2label(), "x") == -1) ||
	    (dt_fatlabel() != NULL && unveil(dt_fatlabel(), "x") == -1) ||
	    (dt_tune2fs() != NULL && unveil(dt_tune2fs(), "x") == -1) ||
	    (dt_mlabel() != NULL && unveil(dt_mlabel(), "x") == -1))
		goto bad;
	for (i = 0; i < s->n; i++) {
		dt_strlcpy(d->name, s->src[i].name, sizeof(d->name));
		d->image = s->src[i].image;
		dt_run_init(&run, d);
		snprintf(tmp, sizeof(tmp), "%s.disktool", run.fstab);
		if (unveil(run.fstab, "rwc") == -1 ||
		    unveil(tmp, "rwc") == -1 ||
		    unveil(run.backups, "rwc") == -1 ||
		    (d->image && unveil(run.target, "rw") == -1))
			goto bad;
		/* The journal: /var/db/disktool, made as root, or by an image. */
		dt_strlcpy(tmp, run.journal, sizeof(tmp));
		if ((slash = strrchr(tmp, '/')) != NULL && slash != tmp) {
			*slash = '\0';
			if (!d->image)
				(void)mkdir(tmp, 0700);
			if (unveil(tmp, "rwc") == -1)
				goto bad;
		}
		dt_strlcpy(tmp, run.backups, sizeof(tmp));
		if ((slash = strrchr(tmp, '/')) != NULL && slash != tmp) {
			*slash = '\0';
			if (unveil(tmp, "rwc") == -1)
				goto bad;
		}
	}
	free(d);
	return unveil(NULL, NULL);
bad:
	free(d);
	return -1;
}

/*
 * The other disks of a FILE: the sources of "copy sd2:a ...", and the
 * chunks of "softraid a ... with=sd2:a", read before the pledge. When the
 * target is an image, they are images too.
 */
#define MAXOTHER	8
struct others {
	int		 n;
	struct dt_disk	*d[MAXOTHER];
	char		*path[MAXOTHER + 1];	/* images, for unveil */
};

static int
find_other(void *arg, const char *name, const struct dt_disk **out,
    char *ebuf, size_t esize)
{
	struct others *o = arg;
	int i;

	for (i = 0; i < o->n; i++)
		if (strcmp(o->d[i]->name, name) == 0) {
			*out = o->d[i];
			return 0;
		}
	snprintf(ebuf, esize, "%s", "the disk cannot be read");
	return -1;
}

/* Reads disk name, if it is another disk and not read yet. */
static void
open_other(const char *name, const struct dt_src *target, struct others *o,
    const struct dt_uses *uses)
{
	struct dt_src src;
	char ebuf[512];
	int i;

	if (name[0] == '\0' || strcmp(name, target->name) == 0)
		return;
	for (i = 0; i < o->n; i++)
		if (strcmp(o->d[i]->name, name) == 0)
			return;
	if (o->n == MAXOTHER)
		errx(1, "a FILE names %d other disks at most", MAXOTHER);
	if ((target->image ? dt_open_image(name, target->secsize, &src, ebuf,
	    sizeof(ebuf)) : dt_open_disk(name, &src, ebuf, sizeof(ebuf))) == -1)
		errx(1, "%s", ebuf);
	if ((o->d[o->n] = malloc(sizeof(*o->d[0]))) == NULL)
		err(1, NULL);
	if (dt_disk_read(&src, o->d[o->n]) == -1)
		errx(1, "%s: cannot read sector 0", name);
	dt_close(&src);
	if (!target->image)
		dt_uses_apply(uses, o->d[o->n]);
	dt_disk_check(o->d[o->n]);
	if (target->image && (o->path[o->n] = strdup(name)) == NULL)
		err(1, NULL);
	o->n++;
}

static void
open_others(const char *text, const struct dt_src *target, struct others *o,
    const struct dt_uses *uses)
{
	struct dt_op op;
	char *copy, *line, *next, ebuf[512];
	int i;

	if ((copy = strdup(text)) == NULL)
		err(1, NULL);
	for (line = copy; line != NULL; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		if (dt_op_parse(line, &op, ebuf, sizeof(ebuf)) != 1)
			continue;
		if (op.kind == DT_OP_COPY)
			open_other(op.from, target, o, uses);
		for (i = 1; (op.kind == DT_OP_SOFTRAID ||
		    op.kind == DT_OP_ATTACH) && i < op.nchunk; i++)
			open_other(op.chunk[i].disk, target, o, uses);
	}
	free(copy);
}

/*
 * disktool apply: checks each operation of FILE against the disk and
 * prints the steps, then the disk after the queue. With -n that is all;
 * without, it asks for the disk's name and runs the steps.
 */
static int
cmd_apply(int argc, char *argv[])
{
	static char steps[64][DT_INFOLEN];
	struct sources s;
	struct dt_disk *base, *cur, *prev;
	struct dt_queue *q;
	struct dt_run run;
	struct others others;
	FILE *tty = stdin;
	char *file, *text, *line, *next, why[512], jpath[1024];
	int i, k, n, lineno = 0, verbose = 0, nflag = 0, rc;

	open_sources(argc, argv, "f:nS:", &verbose, &nflag, &file, 1, &s);
	if (s.n != 1)
		return 1;
	read_duids();
	text = read_file(file);
	if (stopped_move(&s, "Apply does not run until then"))
		return 1;
	memset(&others, 0, sizeof(others));
	open_others(text, &s.src[0], &others, &s.uses);
	/* With FILE on standard input, the answer comes from the terminal. */
	if (!nflag && strcmp(file, "-") == 0 &&
	    (tty = fopen("/dev/tty", "r")) == NULL)
		errx(1, "FILE is standard input, and there is no terminal for "
		    "the question: give FILE as a file");
	if (!nflag && !s.src[0].image && has_move(text)) {
		journal_of(&s.src[0], jpath, sizeof(jpath));
		if (start_flusher(s.src[0].name, jpath) == -1)
			return 1;
	}
	(void)dt_e2fsck();	/* the check steps name it; "stdio" cannot look */
	(void)dt_resize2fs();	/* resize of ext2 needs it */
	(void)dt_e2label();	/* and relabel these */
	(void)dt_fatlabel();
	(void)dt_tune2fs();
	(void)dt_mlabel();
	if (pledge(nflag ? "stdio": "stdio rpath wpath cpath proc exec vminfo "
	    "disklabel unveil", NULL) == -1)
		err(1, "pledge");

	if ((base = malloc(sizeof(*base))) == NULL ||
	    (cur = malloc(sizeof(*cur))) == NULL ||
	    (prev = malloc(sizeof(*prev))) == NULL ||
	    (q = malloc(sizeof(*q))) == NULL)
		err(1, NULL);
	if (read_source(&s, 0, base) == -1)
		errx(1, "%s: cannot read sector 0", s.src[0].name);
	dt_uses_free(&s.uses);
	dt_queue_init(q, base);
	q->find = find_other;
	q->find_arg = &others;
	*cur = *base;

	/* First check every line, then print. */
	for (line = text; line != NULL; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		lineno++;
		if ((rc = dt_queue_add(q, line, cur, why, sizeof(why))) == -1)
			errx(1, "%s:%d: %s: %s", file, lineno, line, why);
	}
	free(text);

	printf("%s: %d operation%s from %s%s\n", base->name, q->n,
	    q->n == 1 ? "" : "s", file, nflag ? "; nothing is written" : "");
	if (q->n > 0)
		printf("Before it writes, Apply saves the tables of %s in "
		    "/var/backups/disktool/.\n", base->name);
	*cur = *base;
	dt_disk_check(cur);
	for (i = 0; i < q->n; i++) {
		*prev = *cur;
		if (dt_op_apply(cur, &q->op[i], why, sizeof(why)) == -1)
			errx(1, "%s: %s", q->op[i].text, why);
		n = dt_op_steps(prev, cur, &q->op[i], steps, 64);
		printf("\n%d. %s\n", i + 1, q->op[i].text);
		for (k = 0; k < n; k++)
			printf("   %s\n", steps[k]);
	}
	printf("\nThe disk after the queue:\n\n");
	dt_show(cur, 0);
	rc = 0;
	if (!nflag && q->n > 0) {
		if (dt_apply_check(base, q, why, sizeof(why)) == -1)
			errx(1, "%s", why);
		dt_run_init(&run, base);
		if (!confirm(tty, "Write to", base->image ?
		    base_name(base->name) : base->name)) {
			printf("Nothing is written.\n");
			return 1;
		}
		lock_down(&run, NULL, others.path, q);
		rc = dt_apply(&run, base, q) == -1;
		printf("\nThe disk now:\n\n");
		dt_show(base, 0);
	}
	free(base);
	free(cur);
	free(prev);
	free(q);
	free(s.src);
	return rc;
}

/*
 * disktool restore DIR [disk | image]: puts back the tables that Apply
 * saved in DIR, on the disk named in the backup or on the one given.
 */
static int
cmd_restore(int argc, char *argv[])
{
	struct dt_backup b;
	struct dt_src src;
	struct dt_disk *d;
	struct dt_uses us;
	struct dt_run run;
	const char *target;
	char why[512];
	int i;

	if (argc != 2 && argc != 3)
		usage();
	dt_bio_start();
	if (pledge("stdio rpath wpath cpath proc exec disklabel vminfo unveil",
	    NULL) == -1)
		err(1, "pledge");
	if (dt_backup_read(argv[1], &b, why, sizeof(why)) == -1)
		errx(1, "%s", why);
	target = argc == 3 ? argv[2] : b.disk;
	if ((b.image ? dt_open_image(target, b.secsize, &src, why,
	    sizeof(why)) : dt_open_disk(target, &src, why, sizeof(why))) == -1)
		errx(1, "%s", why);
	if ((d = malloc(sizeof(*d))) == NULL)
		err(1, NULL);
	if (dt_disk_read(&src, d) == -1)
		errx(1, "%s: cannot read sector 0", target);
	dt_close(&src);
	if (!d->image) {
		dt_uses_load(&us);
		dt_uses_apply(&us, d);
		dt_uses_free(&us);
	}
	dt_disk_check(d);
	for (i = 0; i < d->npart; i++)
		if (d->part[i].letter != 0 && d->part[i].use != 0)
			errx(1, "%s%c is in use: restore needs a disk with "
			    "nothing mounted and no swap", d->name,
			    d->part[i].letter);
	printf("The backup in %s holds these sectors of %s:\n", argv[1],
	    b.disk);
	for (i = 0; i < b.nrange; i++)
		if (b.r[i].times > 1)
			printf("  %s: %llu pieces of %llu sectors, from sector "
			    "%llu, every %llu sectors\n", b.r[i].file,
			    (unsigned long long)b.r[i].times,
			    (unsigned long long)b.r[i].count,
			    (unsigned long long)b.r[i].first,
			    (unsigned long long)b.r[i].step);
		else
			printf("  %s: sectors %llu to %llu\n", b.r[i].file,
			    (unsigned long long)b.r[i].first,
			    (unsigned long long)(b.r[i].first + b.r[i].count -
			    1));
	printf("\nThe disk now:\n\n");
	dt_show(d, 0);
	dt_run_init(&run, d);
	if (!confirm(stdin, "Put the backup back on", d->image ?
	    base_name(d->name) : d->name)) {
		printf("Nothing is written.\n");
		return 1;
	}
	lock_down(&run, argv[1], NULL, NULL);
	if (dt_restore(&run, &b, argv[1], d) == -1)
		return 1;
	printf("\nThe disk now:\n\n");
	dt_show(d, 0);
	free(d);
	return 0;
}

/*
 * disktool resume [-f image | disk] [finish | back]: shows the move that
 * was stopped; finish copies the rest and writes the tables, back puts
 * the copied pieces back. The disk is the one of the journal, or the one
 * given (a disk can get another name after a boot).
 */
static int
cmd_resume(int argc, char *argv[])
{
	static char lines[16][DT_INFOLEN];
	struct dt_journal j;
	struct dt_src src, probe;
	struct dt_disk *d;
	struct dt_uses us;
	struct dt_run run;
	const char *image = NULL, *disk = NULL, *name;
	char path[1024], ebuf[512];
	int ch, k, n, back = -1, rc;

	while ((ch = getopt(argc, argv, "f:")) != -1) {
		switch (ch) {
		case 'f':
			image = optarg;
			break;
		default:
			usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (argc > 0 && strcmp(argv[argc - 1], "finish") == 0) {
		back = 0;
		argc--;
	} else if (argc > 0 && strcmp(argv[argc - 1], "back") == 0) {
		back = 1;
		argc--;
	}
	if (argc > 1 || (argc == 1 && image != NULL))
		usage();
	if (argc == 1)
		disk = argv[0];

	memset(&probe, 0, sizeof(probe));
	probe.image = image != NULL;
	dt_strlcpy(probe.name, image != NULL ? image : "sd0",
	    sizeof(probe.name));
	journal_of(&probe, path, sizeof(path));
	if ((rc = dt_journal_read(path, &j, 0, ebuf, sizeof(ebuf))) == -1)
		errx(1, "%s", ebuf);
	if (rc == 0) {
		printf("No move was stopped: %s is not there.\n", path);
		return 0;
	}
	n = dt_journal_where(&j, lines, 16);
	printf("A move was stopped (%s):\n", path);
	for (k = 0; k < n; k++)
		printf("  %s\n", lines[k]);
	if (back == -1) {
		printf("\"disktool resume%s%s finish\" finishes it; \"... back\" "
		    "puts it back.\n", image != NULL ? " -f " : "",
		    image != NULL ? image : "");
		return 0;
	}
	if (image == NULL && disk == NULL)
		disk = j.disk;
	if (image == NULL && start_flusher(disk, path) == -1)
		return 1;
	if (image == NULL)
		dt_bio_start();
	if (pledge("stdio rpath wpath cpath proc exec disklabel vminfo unveil",
	    NULL) == -1)
		err(1, "pledge");
	if ((image != NULL ? dt_open_image(image, j.secsize, &src, ebuf,
	    sizeof(ebuf)) : dt_open_disk(disk, &src, ebuf, sizeof(ebuf))) == -1)
		errx(1, "%s", ebuf);
	if ((d = malloc(sizeof(*d))) == NULL)
		err(1, NULL);
	if (dt_disk_read(&src, d) == -1)
		errx(1, "%s: cannot read sector 0", src.name);
	dt_close(&src);
	if (!d->image) {
		dt_uses_load(&us);
		dt_uses_apply(&us, d);
		dt_uses_free(&us);
	}
	dt_disk_check(d);
	dt_run_init(&run, d);
	if (strcmp(run.journal, path) != 0)
		errx(1, "the journal of %s is %s, not %s", d->name, run.journal,
		    path);
	printf("\nThe disk now:\n\n");
	dt_show(d, 0);
	name = d->image ? base_name(d->name) : d->name;
	if (!confirm(stdin, back ? "Put the pieces back on" : "Finish the move "
	    "on", name)) {
		printf("Nothing is written.\n");
		return 1;
	}
	lock_down(&run, NULL, NULL, NULL);
	rc = dt_resume(&run, d, back);
	printf("\nThe disk now:\n\n");
	dt_show(d, 0);
	free(d);
	return rc == -1;
}

int
main(int argc, char *argv[])
{
	int mib[2] = { CTL_HW, HW_PHYSMEM64 };
	int64_t mem = 0;
	size_t len = sizeof(mem);

	/* The RAM, for the automatic layout (auto with no ram=). */
	if (sysctl(mib, 2, &mem, &len, NULL, 0) == 0 && mem > 0)
		dt_set_physmem((uint64_t)mem);
	if (argc == 2 && strcmp(argv[1], "-V") == 0) {
		printf("disktool %s\n", DT_VERSION);
		return 0;
	}
	if (argc >= 2 && strcmp(argv[1], "show") == 0)
		return cmd_show(argc - 1, argv + 1);
	if (argc >= 2 && strcmp(argv[1], "apply") == 0)
		return cmd_apply(argc - 1, argv + 1);
	if (argc >= 2 && strcmp(argv[1], "restore") == 0)
		return cmd_restore(argc - 1, argv + 1);
	if (argc >= 2 && strcmp(argv[1], "resume") == 0)
		return cmd_resume(argc - 1, argv + 1);
	if (argc >= 2 && strcmp(argv[1], "find") == 0)
		return cmd_find(argc - 1, argv + 1);
	return cmd_tui(argc, argv);
}
