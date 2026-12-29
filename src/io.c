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
 * io.c: the two backends. A disk is opened read-only through opendev(3)
 * and asked for its size with DIOCGPDINFO; an image is a plain file. Both
 * are read in whole sectors, so the rest of disktool cannot tell them apart.
 *
 * Apply opens the disk or image again, read-write (dt_open_rw). A disk's
 * label is written with DIOCWDINFO, as disklabel(8) writes it; an MBR or
 * GPT is written to the raw disk, and DIOCRLDINFO makes the kernel read
 * the tables again (spike W0: it does not see them before).
 *
 * The test build (-DDT_TEST) writes only to the disks that the test
 * harness names in DISKTOOL_TEST_DISKS, and never to the disk of the
 * root filesystem (plan, rule 8).
 */
#include <sys/param.h>
#include <sys/ioctl.h>
#include <sys/dkio.h>
#include <sys/disklabel.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <util.h>

#include "disktool.h"

int
dt_open_disk(const char *name, struct dt_src *s, char *err, size_t errlen)
{
	struct disklabel dl;
	const char *p;
	char *real;
	int fd;

	memset(s, 0, sizeof(*s));
	s->fd = -1;
	if (*name == '\0' || strlen(name) >= sizeof(s->name)) {
		snprintf(err, errlen, "%s: not a disk name", name);
		return -1;
	}
	for (p = name; *p != '\0'; p++)
		if (!isalnum((unsigned char)*p)) {
			snprintf(err, errlen, "%s: not a disk name", name);
			return -1;
		}
	fd = opendev(name, O_RDONLY, OPENDEV_PART, &real);
	if (fd == -1) {
		snprintf(err, errlen, "%s: %s", name, strerror(errno));
		return -1;
	}
	if (ioctl(fd, DIOCGPDINFO, &dl) == -1) {
		snprintf(err, errlen, "%s: DIOCGPDINFO: %s", name,
		    strerror(errno));
		close(fd);
		return -1;
	}
	if (dl.d_secsize == 0 || dl.d_secsize % DEV_BSIZE != 0) {
		snprintf(err, errlen, "%s: sector size %u is not usable", name,
		    dl.d_secsize);
		close(fd);
		return -1;
	}
	s->fd = fd;
	s->image = 0;
	s->secsize = dl.d_secsize;
	s->nsect = DL_GETDSIZE(&dl);
	dt_strlcpy(s->name, name, sizeof(s->name));
	return 0;
}

static int
has_gpt_sig(int fd, off_t off)
{
	char sig[8];

	return pread(fd, sig, sizeof(sig), off) == (ssize_t)sizeof(sig) &&
	    memcmp(sig, "EFI PART", 8) == 0;
}

/*
 * secsize 0: 512, unless a GPT header is found at byte 4096 and not at
 * byte 512.
 */
int
dt_open_image(const char *path, uint32_t secsize, struct dt_src *s,
    char *err, size_t errlen)
{
	struct stat st;
	int fd;

	memset(s, 0, sizeof(*s));
	s->fd = -1;
	if (strlen(path) >= sizeof(s->name)) {
		snprintf(err, errlen, "%s: name too long", path);
		return -1;
	}
	if ((fd = open(path, O_RDONLY)) == -1) {
		snprintf(err, errlen, "%s: %s", path, strerror(errno));
		return -1;
	}
	if (fstat(fd, &st) == -1 || !S_ISREG(st.st_mode)) {
		snprintf(err, errlen, "%s: not a plain file", path);
		close(fd);
		return -1;
	}
	if (secsize == 0) {
		secsize = 512;
		if (!has_gpt_sig(fd, 512) && has_gpt_sig(fd, 4096))
			secsize = 4096;
	}
	if (secsize % DEV_BSIZE != 0 || secsize > 65536) {
		snprintf(err, errlen, "%u: not a sector size", secsize);
		close(fd);
		return -1;
	}
	s->fd = fd;
	s->image = 1;
	s->secsize = secsize;
	s->nsect = (uint64_t)st.st_size / secsize;
	dt_strlcpy(s->name, path, sizeof(s->name));
	return 0;
}

/* Reads count sectors from sector on; -1 past the end or on an error. */
int
dt_read(const struct dt_src *s, uint64_t sector, uint64_t count, void *buf)
{
	size_t len;
	ssize_t n;

	if (count == 0 || sector >= s->nsect || count > s->nsect - sector)
		return -1;
	if (count > SIZE_MAX / s->secsize)
		return -1;
	len = (size_t)count * s->secsize;
	n = pread(s->fd, buf, len, (off_t)(sector * s->secsize));
	return n == (ssize_t)len ? 0 : -1;
}

/* Reads len bytes at byte offset off, in whole sectors underneath. */
int
dt_read_bytes(const struct dt_src *s, uint64_t off, size_t len, void *buf)
{
	uint64_t first, last;
	uint8_t *tmp;
	int rc;

	if (len == 0)
		return 0;
	first = off / s->secsize;
	last = (off + len - 1) / s->secsize;
	if ((tmp = malloc((size_t)(last - first + 1) * s->secsize)) == NULL)
		return -1;
	rc = dt_read(s, first, last - first + 1, tmp);
	if (rc == 0)
		memcpy(buf, tmp + (off - first * s->secsize), len);
	free(tmp);
	return rc;
}

#ifdef DT_TEST
/* Is word a word of the blank-separated list? */
static int
in_list(const char *list, const char *word)
{
	size_t n = strlen(word);
	const char *p;

	for (p = list; (p = strstr(p, word)) != NULL; p += n)
		if ((p == list || p[-1] == ' ') && (p[n] == '\0' ||
		    p[n] == ' '))
			return 1;
	return 0;
}

/* The DUID of disk name as text, or "" (not a test of its own). */
static void
disk_duid(const char *name, char *out, size_t size)
{
	struct disklabel dl;
	char *real;
	int fd, k;

	out[0] = '\0';
	if ((fd = opendev(name, O_RDONLY, OPENDEV_PART, &real)) == -1)
		return;
	if (ioctl(fd, DIOCGDINFO, &dl) == 0 && size > 16)
		for (k = 0; k < 8; k++)
			snprintf(out + 2 * k, 3, "%02x", dl.d_uid[k]);
	close(fd);
}
#endif

/*
 * May disktool write to disk name? Always, but in the test build: only to
 * a disk of DISKTOOL_TEST_DISKS, and never to the disk of "/".
 */
#ifdef DT_TEST
/* A softraid volume whose chunks are all on disks of list (rule 8). */
static int
volume_in_list(const char *list, const char *name)
{
	const struct dt_biovol *v;
	struct dt_bio b;
	char disk[24];
	int k, letter;

	dt_bio_query(&b);
	if ((v = dt_bio_volume(&b, name)) == NULL || v->nchunk == 0)
		return 0;
	for (k = 0; k < v->nchunk; k++)
		if (dt_devname(v->chunk[k], disk, sizeof(disk), &letter) == -1 ||
		    !in_list(list, disk))
			return 0;
	return 1;
}
#endif

int
dt_allowed(const char *name, char *err, size_t errlen)
{
#ifdef DT_TEST
	struct statfs sf;
	const char *list = getenv("DISKTOOL_TEST_DISKS");
	char root[24], duid[24];
	int letter;

	if (list == NULL || (!in_list(list, name) &&
	    !volume_in_list(list, name))) {
		snprintf(err, errlen, "%s: the test build writes only to the "
		    "disks in DISKTOOL_TEST_DISKS, and to softraid volumes "
		    "whose chunks are all on them", name);
		return -1;
	}
	if (statfs("/", &sf) == -1 || dt_devname(sf.f_mntfromname, root,
	    sizeof(root), &letter) == -1) {
		snprintf(err, errlen, "%s: the disk of / is not known: the "
		    "test build writes nothing", name);
		return -1;
	}
	disk_duid(name, duid, sizeof(duid));
	if (strcmp(root, name) == 0 || strcmp(root, duid) == 0) {
		snprintf(err, errlen, "%s holds the root filesystem: the test "
		    "build never writes to it", name);
		return -1;
	}
#else
	(void)name;
	(void)err;
	(void)errlen;
#endif
	return 0;
}

/* Opens the disk or image of d again, read-write, for Apply. */
int
dt_open_rw(const struct dt_disk *d, struct dt_src *s, char *err,
    size_t errlen)
{
	struct disklabel dl;
	struct stat st;
	char *real;
	int fd;

	memset(s, 0, sizeof(*s));
	s->fd = -1;
	dt_strlcpy(s->name, d->name, sizeof(s->name));
	s->image = d->image;
	s->secsize = d->secsize;
	if (d->image) {
		if ((fd = open(d->name, O_RDWR)) == -1) {
			snprintf(err, errlen, "%s: %s", d->name, strerror(errno));
			return -1;
		}
		if (fstat(fd, &st) == -1 || !S_ISREG(st.st_mode)) {
			snprintf(err, errlen, "%s: not a plain file", d->name);
			close(fd);
			return -1;
		}
		s->nsect = (uint64_t)st.st_size / d->secsize;
	} else {
		if (dt_allowed(d->name, err, errlen) == -1)
			return -1;
		fd = opendev(d->name, O_RDWR, OPENDEV_PART, &real);
		if (fd == -1) {
			snprintf(err, errlen, "%s: %s", d->name, strerror(errno));
			return -1;
		}
		if (ioctl(fd, DIOCGPDINFO, &dl) == -1) {
			snprintf(err, errlen, "%s: DIOCGPDINFO: %s", d->name,
			    strerror(errno));
			close(fd);
			return -1;
		}
		s->nsect = DL_GETDSIZE(&dl);
	}
	s->fd = fd;
	if (s->nsect != d->nsect) {
		snprintf(err, errlen, "%s has %llu sectors now, not %llu",
		    d->name, (unsigned long long)s->nsect,
		    (unsigned long long)d->nsect);
		dt_close(s);
		return -1;
	}
	return 0;
}

/* Writes count sectors from sector on; -1 past the end or on an error. */
int
dt_write(const struct dt_src *s, uint64_t sector, uint64_t count,
    const void *buf)
{
	size_t len;

	if (count == 0 || sector >= s->nsect || count > s->nsect - sector ||
	    count > SIZE_MAX / s->secsize)
		return -1;
	len = (size_t)count * s->secsize;
	return pwrite(s->fd, buf, len, (off_t)(sector * s->secsize)) ==
	    (ssize_t)len ? 0 : -1;
}

/* After a table write: the kernel reads the tables of a disk again. */
int
dt_reload(const struct dt_src *s, char *err, size_t errlen)
{
	if (fsync(s->fd) == -1 && errno != EINVAL) {
		snprintf(err, errlen, "%s: fsync: %s", s->name, strerror(errno));
		return -1;
	}
	if (!s->image && ioctl(s->fd, DIOCRLDINFO, 0) == -1) {
		snprintf(err, errlen, "%s: DIOCRLDINFO: %s", s->name,
		    strerror(errno));
		return -1;
	}
	return 0;
}

/* The kernel's label of a disk (DIOCGDINFO); -1 for an image. */
int
dt_getlabel(const struct dt_src *s, struct disklabel *l)
{
	if (s->image)
		return -1;
	return ioctl(s->fd, DIOCGDINFO, l);
}

/* Writes l: DIOCWDINFO on a disk, the sector at labelsect in an image. */
int
dt_putlabel(const struct dt_src *s, uint64_t labelsect, struct disklabel *l,
    char *err, size_t errlen)
{
	uint8_t *buf;

	if (!s->image) {
		if (ioctl(s->fd, DIOCWDINFO, l) == -1) {
			snprintf(err, errlen, "%s: DIOCWDINFO: %s", s->name,
			    strerror(errno));
			return -1;
		}
		return 0;
	}
	if ((buf = malloc(s->secsize)) == NULL) {
		snprintf(err, errlen, "%s", "out of memory");
		return -1;
	}
	if (dt_read(s, labelsect, 1, buf) == -1) {
		snprintf(err, errlen, "%s: cannot read sector %llu", s->name,
		    (unsigned long long)labelsect);
		free(buf);
		return -1;
	}
	dt_label_sector(l, buf, s->secsize);
	if (dt_write(s, labelsect, 1, buf) == -1 || fsync(s->fd) == -1) {
		snprintf(err, errlen, "%s: cannot write sector %llu: %s",
		    s->name, (unsigned long long)labelsect, strerror(errno));
		free(buf);
		return -1;
	}
	free(buf);
	return 0;
}

void
dt_close(struct dt_src *s)
{
	if (s->fd != -1)
		close(s->fd);
	s->fd = -1;
}
