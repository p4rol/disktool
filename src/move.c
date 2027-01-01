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
 * move.c: the data of a move, chunk by chunk, with a journal (plan, 5.3).
 *
 * The chunks go from the start of the partition when it moves to lower
 * sectors, and from its end when it moves to higher sectors: a chunk is
 * never written over data that is not copied yet. After each chunk, the
 * disk's write cache is flushed and the journal says that the chunk is
 * done. After a stop, the journal tells which chunks are at the new place;
 * the move can then go on (finish) or put the copied chunks back (back).
 *
 * A chunk that is done, or the next one, can be copied again safely when
 * the move is a chunk or more: no chunk is written over its own source.
 * When the move is shorter than a chunk, the write of a chunk is over a
 * part of its own source, and a stop in it leaves a chunk that cannot be
 * read again. Then each chunk goes in the journal first, and after a stop
 * it is written from there.
 *
 * The journal file:
 *
 *   bytes 0 to 4095      the move, as text, with a CRC (written once);
 *   bytes 4096 and 4608  two slots with the state, as text, with a CRC and
 *                        a number; the slot with the higher number is the
 *                        state, and each write goes in the other slot, so
 *                        a torn write leaves the state before it;
 *   bytes 5120 to 5631   a move of the OpenBSD partition or of a logical
 *                        entry: the head of the data for the kept sector
 *                        (the old label sector or the old EBR), with its
 *                        CRC; the data comes after the room of one chunk;
 *   bytes 8192 to 8703   the head of the chunk in the journal, with the
 *                        CRC of its data, which comes after it.
 *
 * A move of the OpenBSD partition (Phase 14) carries its disklabel: the
 * label sector is copied, not blanked. Its old place is still never
 * written while the tables show the old place. On a move to lower
 * sectors, the data that goes there waits in the journal, and
 * dt_move_saved writes it after the tables.
 *
 * A logical MBR entry (Phase 15) that moves to lower sectors can go over
 * its own extended boot record, in the sector before it. The kernel and
 * the tables read the old chain until the new one is written, so the data
 * for that sector waits in the journal too (head line "ebr 1").
 */
#include <sys/types.h>
#include <sys/dkio.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <util.h>

#include "disktool.h"

#define J_MAGIC		"disktool move journal 1"
#define J_HEAD		4096
#define J_SLOT		4096
#define J_SLOTSIZE	512
#define J_BUFHEAD	8192
#define J_BUFDATA	(8192 + 512)
#define J_KEEPHEAD	5120
#define J_KEEPDATA(j)	(J_BUFDATA + (off_t)((j)->chunk * (j)->secsize))

static int fail(char *, size_t, const char *, ...)
    __attribute__((__format__(__printf__, 3, 4)));

static int
fail(char *err, size_t size, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(err, size, fmt, ap);
	va_end(ap);
	return -1;
}

static const char *
state_name(int state)
{
	return state == DT_J_BACK ? "back" : state == DT_J_TABLES ? "tables" :
	    "copy";
}

#ifdef DT_TEST
/*
 * The crash tests: DISKTOOL_STOP=N:P stops disktool with SIGKILL at point
 * P of the Nth chunk that this run copies, counted from 0: c (the journal
 * file is made, its head is not written), d (the data of
 * the chunk is in the journal, its head is not), b (the chunk is in the
 * journal), h (half of the chunk is written), w (written), s (the cache
 * is flushed), j (the journal says it is done); or at t (the journal says
 * "tables") or r (the tables are written, and the journal is still
 * there). DISKTOOL_SLOW=MS waits MS milliseconds after each chunk.
 */
static uint64_t stop_count;

void
dt_stop_reset(void)
{
	stop_count = 0;
}

static int
stop_now(int point)
{
	const char *e = getenv("DISKTOOL_STOP");
	unsigned long long n;
	char p;

	if (e == NULL || sscanf(e, "%llu:%c", &n, &p) != 2 || p != point)
		return 0;
	if (point != 'c' && point != 't' && point != 'r' && point != 'o' &&
	    n != stop_count)
		return 0;
	printf("   test: stopped at %s\n", e);
	fflush(stdout);
	return 1;
}

void
dt_stop_here(int point)
{
	if (stop_now(point))
		raise(SIGKILL);
}

static void
next_chunk(void)
{
	const char *e = getenv("DISKTOOL_SLOW");

	stop_count++;
	if (e != NULL && atoi(e) > 0)
		usleep((useconds_t)atoi(e) * 1000);
}
#else
#define next_chunk()	do { } while (0)
#endif

/*
 * The flusher. pledge(2) allows no DIOCCACHESYNC, so a child that disktool
 * starts before its pledge flushes the write caches, on a byte from a
 * socket: the index of a disk that Apply may write to, or FLUSH_JOURNAL
 * for the disk of the journal (fsync(2) does not flush the write cache of
 * a disk). The child opens these disks first, then sees only /dev, and
 * does nothing else; it stops when disktool closes the socket or stops.
 * FLUSH_OPEN, a length and a name: it opens one more disk, one that was
 * plugged in while the screen runs (D21), for one Apply; FLUSH_CLOSE and
 * its index close it again, so that it can go away.
 */
#define FLUSH_MAX	32
#define FLUSH_CLOSE	253
#define FLUSH_OPEN	254
#define FLUSH_JOURNAL	255

static int flusher = -1;
static int flush_n;
static char flush_name[FLUSH_MAX][256];

static int
cache_sync(int fd)
{
	int force = 1;

	if (ioctl(fd, DIOCCACHESYNC, &force) == -1 && errno != ENOTTY &&
	    errno != EINVAL && errno != ENODEV && errno != EOPNOTSUPP)
		return -1;
	return 0;
}

/* Reads len bytes from sock, or stops the child. */
static void
flush_read(int sock, void *buf, size_t len)
{
	ssize_t k;

	while ((k = read(sock, buf, len)) == -1 && errno == EINTR)
		;
	if (k != (ssize_t)len)
		_exit(0);
}

/* A disk name such as sd3 or vnd0: letters, then digits. */
static int
disk_name_ok(const char *s)
{
	size_t i = 0;

	while (s[i] >= 'a' && s[i] <= 'z')
		i++;
	if (i == 0 || s[i] < '0' || s[i] > '9')
		return 0;
	while (s[i] >= '0' && s[i] <= '9')
		i++;
	return s[i] == '\0';
}

static void
flush_loop(int sock, int *fds, int n, int jfd)
{
	unsigned char c, r, len, reply[2];
	char name[64];
	ssize_t k;
	int fd, j;

	for (;;) {
		if ((k = read(sock, &c, 1)) == -1 && errno == EINTR)
			continue;
		if (k != 1)
			_exit(0);
		if (c == FLUSH_OPEN) {
			flush_read(sock, &len, 1);
			if (len >= sizeof(name))
				_exit(0);
			flush_read(sock, name, len);
			name[len] = '\0';
			for (j = 0; j < n && fds[j] != -1; j++)
				;
			r = 0;
			if (j >= FLUSH_MAX || !disk_name_ok(name))
				r = EINVAL;
			else if ((fd = opendev(name, O_RDWR, OPENDEV_PART,
			    NULL)) == -1)
				r = errno > 0 && errno < 255 ?
				    (unsigned char)errno : EIO;
			else {
				fds[j] = fd;
				if (j == n)
					n++;
			}
			reply[0] = r;
			reply[1] = (unsigned char)j;
			if (write(sock, reply, 2) != 2)
				_exit(0);
			continue;
		}
		if (c == FLUSH_CLOSE) {
			flush_read(sock, &len, 1);
			if (len < n && fds[len] != -1) {
				close(fds[len]);
				fds[len] = -1;
			}
			r = 0;
			if (write(sock, &r, 1) != 1)
				_exit(0);
			continue;
		}
		fd = c == FLUSH_JOURNAL ? jfd : c < n ? fds[c] : -1;
		r = 0;
		if (fd == -1)
			r = c == FLUSH_JOURNAL ? 0 : ENXIO;
		else if (cache_sync(fd) == -1)
			r = errno > 0 && errno < 255 ? (unsigned char)errno : EIO;
		if (write(sock, &r, 1) != 1)
			_exit(0);
	}
}

/*
 * The disk of the folder of the journal at path, or of the folder above
 * it before it is made. -1: not a disk (such as mfs).
 */
static int
journal_disk(const char *path, char *disk, size_t size)
{
	struct statfs sf;
	char dir[PATH_MAX], *slash;
	int i, letter;

	dt_strlcpy(dir, path, sizeof(dir));
	for (i = 0; i < 2; i++) {
		if ((slash = strrchr(dir, '/')) == NULL)
			return -1;
		if (slash == dir)
			slash[1] = '\0';
		else
			*slash = '\0';
		if (statfs(dir, &sf) == 0)
			return dt_devname(sf.f_mntfromname, disk, size,
			    &letter);
	}
	return -1;
}

/*
 * Starts the flusher for disks[0..n-1] and the disk of journal (NULL:
 * none). Call it before pledge(2), once.
 */
int
dt_flusher_start(const char *const *disks, int n, const char *journal, char *err,
    size_t esize)
{
	int sv[2], fds[FLUSH_MAX], i, jfd = -1;
	char jdisk[64];

	if (flusher != -1)
		return 0;
	if (n > FLUSH_MAX)
		n = FLUSH_MAX;
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1)
		return fail(err, esize, "socketpair: %s", strerror(errno));
	switch (fork()) {
	case -1:
		close(sv[0]);
		close(sv[1]);
		return fail(err, esize, "fork: %s", strerror(errno));
	case 0:
		close(sv[0]);
		signal(SIGINT, SIG_IGN);
		signal(SIGQUIT, SIG_IGN);
		signal(SIGTSTP, SIG_IGN);
		signal(SIGHUP, SIG_IGN);
		for (i = 0; i < n; i++)
			fds[i] = opendev(disks[i], O_RDWR, OPENDEV_PART, NULL);
		if (journal != NULL && journal_disk(journal, jdisk,
		    sizeof(jdisk)) == 0)
			jfd = opendev(jdisk, O_RDWR, OPENDEV_PART, NULL);
		if (unveil("/dev", "rw") == -1 || unveil(NULL, NULL) == -1)
			_exit(1);
		flush_loop(sv[1], fds, n, jfd);
		_exit(0);
	}
	close(sv[1]);
	if (fcntl(sv[0], F_SETFD, FD_CLOEXEC) == -1) {
		close(sv[0]);
		return fail(err, esize, "fcntl: %s", strerror(errno));
	}
	flusher = sv[0];
	flush_n = n;
	for (i = 0; i < n; i++)
		dt_strlcpy(flush_name[i], disks[i], sizeof(flush_name[i]));
	return 0;
}

/*
 * A disk that came while the screen runs: the flusher opens it too, for
 * an Apply, so that Apply can flush its write cache. Returns 1 when it
 * opened it, 0 when it has it already or there is no flusher (only
 * images), -1 on an error.
 */
int
dt_flusher_add(const char *name, char *err, size_t esize)
{
	unsigned char msg[2 + 64], r[2];
	size_t len = strlen(name);
	ssize_t k;
	int i;

	if (flusher == -1)
		return 0;
	for (i = 0; i < flush_n; i++)
		if (strcmp(flush_name[i], name) == 0)
			return 0;
	if (len >= 64)
		return fail(err, esize, "%s: not a disk name", name);
	msg[0] = FLUSH_OPEN;
	msg[1] = (unsigned char)len;
	memcpy(msg + 2, name, len);
	if (send(flusher, msg, len + 2, MSG_NOSIGNAL) != (ssize_t)(len + 2))
		return fail(err, esize, "%s: the flusher is gone", name);
	while ((k = recv(flusher, r, 2, MSG_WAITALL)) == -1 && errno == EINTR)
		;
	if (k != 2)
		return fail(err, esize, "%s: the flusher is gone", name);
	if (r[0] != 0)
		return fail(err, esize, "%s: the flusher cannot open it: %s",
		    name, strerror(r[0]));
	dt_strlcpy(flush_name[r[1]], name, sizeof(flush_name[0]));
	if (r[1] >= flush_n)
		flush_n = r[1] + 1;
	return 1;
}

/* The flusher closes the disk that dt_flusher_add() opened. */
void
dt_flusher_drop(const char *name)
{
	unsigned char msg[2], r;
	int i;

	if (flusher == -1)
		return;
	for (i = 0; i < flush_n; i++)
		if (strcmp(flush_name[i], name) == 0)
			break;
	if (i == flush_n)
		return;
	msg[0] = FLUSH_CLOSE;
	msg[1] = (unsigned char)i;
	if (send(flusher, msg, 2, MSG_NOSIGNAL) == 2)
		while (recv(flusher, &r, 1, 0) == -1 && errno == EINTR)
			;
	flush_name[i][0] = '\0';
}

/* Asks the flusher to flush disk index i; errno is set on an error. */
static int
flush_ask(int i)
{
	unsigned char c = (unsigned char)i, r;
	ssize_t k;

	if (send(flusher, &c, 1, MSG_NOSIGNAL) != 1) {
		errno = EPIPE;
		return -1;
	}
	while ((k = recv(flusher, &r, 1, 0)) == -1 && errno == EINTR)
		;
	if (k != 1) {
		errno = EPIPE;
		return -1;
	}
	if (r != 0) {
		errno = r;
		return -1;
	}
	return 0;
}

/*
 * Flushes the disk's write cache (DIOCCACHESYNC), through the flusher when
 * it runs; vnd(4) has no cache. An image: fsync(2).
 */
int
dt_sync(const struct dt_src *s, char *err, size_t esize)
{
	int i;

	if (s->image) {
		if (fsync(s->fd) == -1)
			return fail(err, esize, "%s: fsync: %s", s->name,
			    strerror(errno));
		return 0;
	}
	if (flusher == -1) {
		if (cache_sync(s->fd) == -1)
			return fail(err, esize, "%s: DIOCCACHESYNC: %s",
			    s->name, strerror(errno));
		return 0;
	}
	for (i = 0; i < flush_n; i++)
		if (strcmp(flush_name[i], s->name) == 0)
			break;
	if (i == flush_n)
		return fail(err, esize, "%s: disktool cannot flush its write "
		    "cache (not a disk of the command line)", s->name);
	if (flush_ask(i) == -1)
		return fail(err, esize, "%s: DIOCCACHESYNC: %s", s->name,
		    errno == EPIPE ? "the flusher stopped" : strerror(errno));
	return 0;
}

/* The journal on the disk: fsync(2), then the write cache of its disk. */
static int
jsync(const struct dt_journal *j)
{
	if (fsync(j->fd) == -1)
		return -1;
	if (flusher != -1 && !j->image && flush_ask(FLUSH_JOURNAL) == -1)
		return -1;
	return 0;
}

static int
sync_dir(const char *path)
{
	char dir[PATH_MAX], *slash;
	int fd, rc;

	dt_strlcpy(dir, path, sizeof(dir));
	if ((slash = strrchr(dir, '/')) == NULL)
		dt_strlcpy(dir, ".", sizeof(dir));
	else if (slash == dir)
		slash[1] = '\0';
	else
		*slash = '\0';
	if ((fd = open(dir, O_RDONLY | O_DIRECTORY)) == -1)
		return -1;
	rc = fsync(fd);
	close(fd);
	return rc;
}

/* Adds "crc X" for all of buf before it. */
static size_t
add_crc(char *buf, size_t n, size_t size)
{
	int k;

	if (n >= size)
		return size;
	k = snprintf(buf + n, size - n, "crc %08x\n", dt_crc32(buf, n));
	return k < 0 || (size_t)k >= size - n ? size : n + (size_t)k;
}

/* Is buf (len bytes, NUL at the end) text whose last line is its CRC? */
static int
crc_good(const char *buf)
{
	const char *c;
	unsigned int want;

	if ((c = strstr(buf, "\ncrc ")) == NULL)
		return 0;
	c++;
	if (sscanf(c, "crc %8x", &want) != 1)
		return 0;
	return dt_crc32(buf, (size_t)(c - buf)) == want;
}

/* The value of "key value" in text, to the end of its line. */
static int
value(const char *text, const char *key, char *out, size_t size)
{
	const char *p = text, *e;
	size_t klen = strlen(key), n;

	for (; p != NULL && *p != '\0'; p = strchr(p, '\n') ?
	    strchr(p, '\n') + 1 : NULL) {
		if (strncmp(p, key, klen) != 0 || p[klen] != ' ')
			continue;
		p += klen + 1;
		e = strchr(p, '\n');
		n = e != NULL ? (size_t)(e - p) : strlen(p);
		if (n >= size)
			return -1;
		memcpy(out, p, n);
		out[n] = '\0';
		return 0;
	}
	return -1;
}

static int
number(const char *text, const char *key, uint64_t *out)
{
	char v[32], *end;

	if (value(text, key, v, sizeof(v)) == -1 || v[0] == '\0')
		return -1;
	errno = 0;
	*out = strtoull(v, &end, 10);
	return *end != '\0' || errno != 0 ? -1 : 0;
}

static int
write_at(int fd, off_t off, const void *buf, size_t len)
{
	return pwrite(fd, buf, len, off) == (ssize_t)len ? 0 : -1;
}

/* Writes the state in the slot after the one of now. */
int
dt_journal_state(struct dt_journal *j, int state, uint64_t done,
    uint64_t total, char *err, size_t esize)
{
	char slot[J_SLOTSIZE];
	size_t n;

	memset(slot, 0, sizeof(slot));
	n = (size_t)snprintf(slot, sizeof(slot), "seq %llu\nstate %s\ndone "
	    "%llu\ntotal %llu\n", (unsigned long long)(j->seq + 1),
	    state_name(state), (unsigned long long)done,
	    (unsigned long long)total);
	add_crc(slot, n, sizeof(slot));
	if (write_at(j->fd, J_SLOT + J_SLOTSIZE * (off_t)((j->seq + 1) & 1),
	    slot, sizeof(slot)) == -1 || jsync(j) == -1)
		return fail(err, esize, "%s: %s", j->path, strerror(errno));
	j->seq++;
	j->state = state;
	j->done = done;
	j->total = total;
	return 0;
}

static void
target_name(const struct dt_journal *j, char *buf, size_t size)
{
	if (j->letter != 0)
		snprintf(buf, size, "%c", j->letter);
	else
		snprintf(buf, size, "%s%d", j->table == DT_TAB_GPT ? "gpt" :
		    "mbr", j->entry);
}

/*
 * Makes the journal of the move j: its head, and the state "copy 0". It is
 * written as PATH.new, then renamed: a stop while it is made leaves no
 * journal that cannot be read (no chunk has moved then).
 */
int
dt_journal_start(struct dt_journal *j, char *err, size_t esize)
{
	struct stat st;
	char *buf, name[16], keep[24] = "-", tmp[sizeof(j->path) + 4];
	size_t n;

	if ((buf = calloc(1, J_BUFDATA)) == NULL)
		return fail(err, esize, "%s", "out of memory");
	target_name(j, name, sizeof(name));
	if (j->keep != UINT64_MAX)
		snprintf(keep, sizeof(keep), "%llu", (unsigned long long)j->keep);
	n = (size_t)snprintf(buf, J_HEAD, "%s\ndisk %s\nimage %d\nsecsize %u\n"
	    "sectors %llu\nduid %s\nop %s\ntarget %s\nfs %d\nfrom %llu\nto "
	    "%llu\nlength %llu\nchunk %llu\nbuffered %d\nlabel %s\n", J_MAGIC,
	    j->disk,
	    j->image, j->secsize, (unsigned long long)j->nsect,
	    j->duid[0] != '\0' ? j->duid : "-", j->op, name, j->fs,
	    (unsigned long long)j->src, (unsigned long long)j->dst,
	    (unsigned long long)j->len, (unsigned long long)j->chunk,
	    j->buffered, keep);
	if (j->area != UINT64_MAX && n < J_HEAD)
		n += (size_t)snprintf(buf + n, J_HEAD - n, "area %llu\nboot %d\n",
		    (unsigned long long)j->area, j->boot);
	if (j->ebr && n < J_HEAD)
		n += (size_t)snprintf(buf + n, J_HEAD - n, "ebr 1\n");
	if (n >= J_HEAD - 16 || add_crc(buf, n, J_HEAD) >= J_HEAD) {
		free(buf);
		return fail(err, esize, "%s", "the journal head is too long");
	}
	if (stat(j->path, &st) == 0) {
		free(buf);
		return fail(err, esize, "%s exists: a move was stopped; "
		    "disktool resume finishes it or puts it back", j->path);
	}
	snprintf(tmp, sizeof(tmp), "%s.new", j->path);
	if ((j->fd = open(tmp, O_RDWR | O_CREAT | O_TRUNC, 0600)) == -1) {
		free(buf);
		return fail(err, esize, "%s: %s", tmp, strerror(errno));
	}
#ifdef DT_TEST
	if (stop_now('c'))
		raise(SIGKILL);
#endif
	if (write_at(j->fd, 0, buf, J_BUFDATA) == -1 || jsync(j) == -1) {
		free(buf);
		return fail(err, esize, "%s: %s", tmp, strerror(errno));
	}
	free(buf);
	j->seq = 0;
	if (dt_journal_state(j, DT_J_COPY, 0, 0, err, esize) == -1)
		return -1;
	if (rename(tmp, j->path) == -1 || sync_dir(j->path) == -1 ||
	    jsync(j) == -1)
		return fail(err, esize, "%s: %s", j->path, strerror(errno));
	return 0;
}

/*
 * Reads the journal at path: 1 when there is one, 0 when there is none,
 * -1 when it cannot be read. With rw, it stays open for writes.
 */
int
dt_journal_read(const char *path, struct dt_journal *j, int rw, char *err,
    size_t esize)
{
	char head[J_HEAD + 1], slot[J_SLOTSIZE + 1], v[300];
	struct dt_journal best;
	uint64_t x;
	int i, found = 0, e = -1, t = 0;

	memset(j, 0, sizeof(*j));
	j->fd = -1;
	j->entry = -1;
	dt_strlcpy(j->path, path, sizeof(j->path));
	if ((j->fd = open(path, rw ? O_RDWR : O_RDONLY)) == -1) {
		if (errno == ENOENT)
			return 0;
		return fail(err, esize, "%s: %s", path, strerror(errno));
	}
	memset(head, 0, sizeof(head));
	if (pread(j->fd, head, J_HEAD, 0) != J_HEAD || !crc_good(head) ||
	    strncmp(head, J_MAGIC "\n", strlen(J_MAGIC) + 1) != 0)
		goto bad;
	if (value(head, "disk", j->disk, sizeof(j->disk)) == -1 ||
	    value(head, "op", j->op, sizeof(j->op)) == -1 ||
	    value(head, "duid", j->duid, sizeof(j->duid)) == -1 ||
	    value(head, "target", v, sizeof(v)) == -1)
		goto bad;
	if (strcmp(j->duid, "-") == 0)
		j->duid[0] = '\0';
	if (v[0] >= 'a' && v[0] <= 'p' && v[1] == '\0')
		j->letter = v[0];
	else if (sscanf(v, "gpt%d", &e) == 1)
		t = DT_TAB_GPT;
	else if (sscanf(v, "mbr%d", &e) == 1)
		t = DT_TAB_MBR;
	else
		goto bad;
	j->entry = j->letter != 0 ? -1 : e;
	j->table = t;
	if (number(head, "image", &x) == -1)
		goto bad;
	j->image = x != 0;
	if (number(head, "secsize", &x) == -1 || x == 0 || x > 65536)
		goto bad;
	j->secsize = (uint32_t)x;
	if (number(head, "fs", &x) == -1)
		goto bad;
	j->fs = (int)x;
	if (number(head, "buffered", &x) == -1)
		goto bad;
	j->buffered = x != 0;
	if (value(head, "label", v, sizeof(v)) == -1)
		goto bad;
	j->keep = UINT64_MAX;
	if (strcmp(v, "-") != 0 && number(head, "label", &j->keep) == -1)
		goto bad;
	/* A move of the OpenBSD partition: the old start of its area. */
	j->area = UINT64_MAX;
	if (value(head, "area", v, sizeof(v)) == 0) {
		if (number(head, "area", &j->area) == -1 ||
		    number(head, "boot", &x) == -1 || j->keep == UINT64_MAX)
			goto bad;
		j->boot = x != 0;
	}
	/* A logical entry: keep is its old EBR. */
	if (value(head, "ebr", v, sizeof(v)) == 0) {
		if (j->keep == UINT64_MAX || j->area != UINT64_MAX)
			goto bad;
		j->ebr = 1;
	}
	if (number(head, "sectors", &j->nsect) == -1 ||
	    number(head, "from", &j->src) == -1 ||
	    number(head, "to", &j->dst) == -1 ||
	    number(head, "length", &j->len) == -1 ||
	    number(head, "chunk", &j->chunk) == -1 || j->chunk == 0 ||
	    j->len == 0 || j->src == j->dst)
		goto bad;

	for (i = 0; i < 2; i++) {
		memset(slot, 0, sizeof(slot));
		if (pread(j->fd, slot, J_SLOTSIZE, J_SLOT + J_SLOTSIZE * i) !=
		    J_SLOTSIZE || !crc_good(slot))
			continue;
		best = *j;
		if (number(slot, "seq", &best.seq) == -1 ||
		    number(slot, "done", &best.done) == -1 ||
		    number(slot, "total", &best.total) == -1 ||
		    value(slot, "state", v, sizeof(v)) == -1)
			continue;
		if (strcmp(v, "copy") == 0)
			best.state = DT_J_COPY;
		else if (strcmp(v, "back") == 0)
			best.state = DT_J_BACK;
		else if (strcmp(v, "tables") == 0)
			best.state = DT_J_TABLES;
		else
			continue;
		if (!found || best.seq > j->seq) {
			j->seq = best.seq;
			j->state = best.state;
			j->done = best.done;
			j->total = best.total;
			found = 1;
		}
	}
	if (!found || j->done > dt_journal_chunks(j) ||
	    j->total > dt_journal_chunks(j) ||
	    (j->state == DT_J_BACK && j->done > j->total))
		goto bad;
	if (!rw) {
		close(j->fd);
		j->fd = -1;
	}
	return 1;
bad:
	close(j->fd);
	j->fd = -1;
	return fail(err, esize, "%s cannot be read: it is not a journal of "
	    "this disktool, or it is damaged", path);
}

int
dt_journal_remove(struct dt_journal *j, char *err, size_t esize)
{
	if (j->fd != -1)
		close(j->fd);
	j->fd = -1;
	if (unlink(j->path) == -1 || sync_dir(j->path) == -1)
		return fail(err, esize, "%s: %s", j->path, strerror(errno));
	return 0;
}

uint64_t
dt_journal_chunks(const struct dt_journal *j)
{
	return (j->len + j->chunk - 1) / j->chunk;
}

/*
 * Chunk k of a move, in the order of the copy: the first k chunks of a
 * move to lower sectors are at the start, and at the end for a move to
 * higher sectors. *rel: where it starts in the partition.
 */
static void
chunk_at(const struct dt_journal *j, uint64_t k, uint64_t *rel,
    uint64_t *cnt)
{
	uint64_t a = k * j->chunk;

	*cnt = j->len - a < j->chunk ? j->len - a : j->chunk;
	*rel = j->dst < j->src ? a : j->len - a - *cnt;
}

/* Sectors lo to hi - 1 of the partition: those of chunks k0 to k1 - 1. */
static void
chunks_span(const struct dt_journal *j, uint64_t k0, uint64_t k1,
    uint64_t *lo, uint64_t *hi)
{
	uint64_t a = k0 * j->chunk, b = k1 * j->chunk;

	if (a > j->len)
		a = j->len;
	if (b > j->len)
		b = j->len;
	if (j->dst < j->src) {
		*lo = a;
		*hi = b;
	} else {
		*lo = j->len - b;
		*hi = j->len - a;
	}
}

/*
 * The chunk in the journal: its data, always the data of chunk k as it
 * was before the move, and where it goes (copy: to the new place; back:
 * to the old place).
 */
static int
put_buffer(struct dt_journal *j, int state, uint64_t k, const uint8_t *data,
    uint64_t cnt, char *err, size_t esize)
{
	char head[J_SLOTSIZE];
	size_t n, len = (size_t)(cnt * j->secsize);

	memset(head, 0, sizeof(head));
	n = (size_t)snprintf(head, sizeof(head), "phase %s\nchunk %llu\ncount "
	    "%llu\ndata %08x\n", state_name(state), (unsigned long long)k,
	    (unsigned long long)cnt, dt_crc32(data, len));
	add_crc(head, n, sizeof(head));
	if (write_at(j->fd, J_BUFDATA, data, len) == -1)
		return fail(err, esize, "%s: %s", j->path, strerror(errno));
#ifdef DT_TEST
	if (stop_now('d')) {
		fsync(j->fd);
		raise(SIGKILL);
	}
#endif
	if (write_at(j->fd, J_BUFHEAD, head, sizeof(head)) == -1 ||
	    jsync(j) == -1)
		return fail(err, esize, "%s: %s", j->path, strerror(errno));
	return 0;
}

/* Is chunk k for state in the journal, whole? Then it is in data. */
static int
get_buffer(const struct dt_journal *j, int state, uint64_t k, uint8_t *data,
    uint64_t cnt)
{
	char head[J_SLOTSIZE + 1], v[16];
	uint64_t hk, hc, crc;
	size_t len = (size_t)(cnt * j->secsize);

	memset(head, 0, sizeof(head));
	if (j->fd == -1 || pread(j->fd, head, J_SLOTSIZE, J_BUFHEAD) !=
	    J_SLOTSIZE || !crc_good(head) ||
	    value(head, "phase", v, sizeof(v)) == -1 ||
	    strcmp(v, state_name(state)) != 0 ||
	    number(head, "chunk", &hk) == -1 || hk != k ||
	    number(head, "count", &hc) == -1 || hc != cnt ||
	    value(head, "data", v, sizeof(v)) == -1)
		return 0;
	crc = strtoull(v, NULL, 16);
	if (pread(j->fd, data, len, J_BUFDATA) != (ssize_t)len)
		return 0;
	return dt_crc32(data, len) == (uint32_t)crc;
}

/* The label sector is never copied: its copy is zeros. */
static void
blank_label(const struct dt_src *s, uint64_t keep, uint64_t from,
    uint64_t cnt, uint8_t *buf)
{
	if (keep >= from && keep < from + cnt)
		memset(buf + (keep - from) * s->secsize, 0, s->secsize);
}

/*
 * Does a move of the OpenBSD partition write sectors to to to + cnt - 1
 * over the old label sector, or the move of a logical entry over its old
 * EBR (Phase 15)? The data for that sector waits in the journal.
 */
static int
saves(const struct dt_journal *j)
{
	return j->area != UINT64_MAX || j->ebr;
}

static int
keeps(const struct dt_journal *j, uint64_t to, uint64_t cnt)
{
	return saves(j) && j->keep >= to && j->keep < to + cnt;
}

/* The data for the old label sector, in the journal. */
static int
put_keep(struct dt_journal *j, const uint8_t *data, char *err, size_t esize)
{
	char head[J_SLOTSIZE];
	size_t n;

	memset(head, 0, sizeof(head));
	n = (size_t)snprintf(head, sizeof(head), "sector %llu\ndata %08x\n",
	    (unsigned long long)j->keep, dt_crc32(data, j->secsize));
	add_crc(head, n, sizeof(head));
	if (write_at(j->fd, J_KEEPDATA(j), data, j->secsize) == -1 ||
	    jsync(j) == -1 ||
	    write_at(j->fd, J_KEEPHEAD, head, sizeof(head)) == -1 ||
	    jsync(j) == -1)
		return fail(err, esize, "%s: %s", j->path, strerror(errno));
	return 0;
}

/* Is the data for the old label sector in the journal, whole? */
static int
get_keep(const struct dt_journal *j, uint8_t *data)
{
	char head[J_SLOTSIZE + 1], v[16];
	uint64_t sect;

	memset(head, 0, sizeof(head));
	if (j->fd == -1 || pread(j->fd, head, J_SLOTSIZE, J_KEEPHEAD) !=
	    J_SLOTSIZE || !crc_good(head) ||
	    number(head, "sector", &sect) == -1 || sect != j->keep ||
	    value(head, "data", v, sizeof(v)) == -1 ||
	    pread(j->fd, data, j->secsize, J_KEEPDATA(j)) !=
	    (ssize_t)j->secsize)
		return 0;
	return dt_crc32(data, j->secsize) == (uint32_t)strtoull(v, NULL, 16);
}

/*
 * The data for the old label sector, which a move of the OpenBSD
 * partition to lower sectors did not write: it goes there now, after the
 * tables show the new place.
 */
int
dt_move_saved(const struct dt_src *s, struct dt_journal *j, char *err,
    size_t esize)
{
	uint8_t *buf;
	int rc = 0;

	if (!keeps(j, j->dst, j->len))
		return 0;
	if ((buf = malloc(j->secsize)) == NULL)
		return fail(err, esize, "%s", "out of memory");
	if (!get_keep(j, buf))
		rc = fail(err, esize, "the data for sector %llu is not in the "
		    "journal %s", (unsigned long long)j->keep, j->path);
	else if (dt_write(s, j->keep, 1, buf) == -1)
		rc = fail(err, esize, "%s: cannot write sector %llu: %s",
		    s->name, (unsigned long long)j->keep, strerror(errno));
	else if (dt_sync(s, err, esize) == -1)
		rc = -1;
	else
		printf("   sector %llu: its data, from the journal\n",
		    (unsigned long long)j->keep);
	free(buf);
	return rc;
}

/* Writes cnt sectors at to, but never the label sector keep. */
static int
put_sectors(const struct dt_src *s, uint64_t to, uint64_t cnt,
    const uint8_t *buf, uint64_t keep)
{
	uint64_t a;

	if (keep < to || keep >= to + cnt)
		return dt_write(s, to, cnt, buf);
	a = keep - to;
	if (a > 0 && dt_write(s, to, a, buf) == -1)
		return -1;
	if (cnt - a - 1 > 0 && dt_write(s, keep + 1, cnt - a - 1, buf +
	    (a + 1) * s->secsize) == -1)
		return -1;
	return 0;
}

static void
progress(const char *what, uint64_t k, uint64_t n)
{
	if (n >= 20 && k < n && (k * 10 / n) != ((k + 1) * 10 / n))
		printf("   %s: %llu of %llu pieces\n", what,
		    (unsigned long long)(k + 1), (unsigned long long)n);
	fflush(stdout);
}

/*
 * One chunk: from sector from to sector to, through the journal when the
 * move is shorter than a chunk; then the cache flush and the new state.
 */
static int
one_chunk(const struct dt_src *s, struct dt_journal *j, int state,
    uint64_t k, uint64_t from, uint64_t to, uint64_t cnt, uint8_t *buf,
    uint64_t done, char *err, size_t esize)
{
	if (dt_read(s, from, cnt, buf) == -1)
		return fail(err, esize, "%s: cannot read sectors %llu to %llu: "
		    "%s", s->name, (unsigned long long)from,
		    (unsigned long long)(from + cnt - 1), strerror(errno));
	if (!saves(j))
		blank_label(s, j->keep, from, cnt, buf);
	else if (state == DT_J_BACK && keeps(j, from, cnt) &&
	    !get_keep(j, buf + (j->keep - from) * s->secsize))
		return fail(err, esize, "the data for sector %llu is not in the "
		    "journal %s", (unsigned long long)j->keep, j->path);
	if (state == DT_J_COPY && keeps(j, to, cnt) &&
	    put_keep(j, buf + (j->keep - to) * s->secsize, err, esize) == -1)
		return -1;
	if (j->buffered) {
		if (put_buffer(j, state, k, buf, cnt, err, esize) == -1)
			return -1;
#ifdef DT_TEST
		dt_stop_here('b');
#endif
	}
#ifdef DT_TEST
	/* A write that a power cut tears: half of it is on the disk. */
	if (stop_now('h')) {
		if (cnt / 2 > 0)
			(void)put_sectors(s, to, cnt / 2, buf, j->keep);
		fsync(s->fd);
		raise(SIGKILL);
	}
#endif
	if (put_sectors(s, to, cnt, buf, j->keep) == -1)
		return fail(err, esize, "%s: cannot write sectors %llu to %llu: "
		    "%s", s->name, (unsigned long long)to,
		    (unsigned long long)(to + cnt - 1), strerror(errno));
#ifdef DT_TEST
	dt_stop_here('w');
#endif
	if (dt_sync(s, err, esize) == -1)
		return -1;
#ifdef DT_TEST
	dt_stop_here('s');
#endif
	if (dt_journal_state(j, state, done, j->total, err, esize) == -1)
		return -1;
#ifdef DT_TEST
	dt_stop_here('j');
#endif
	next_chunk();
	return 0;
}

/*
 * A chunk that went in the journal before a stop: it is written from
 * there, as its source may be half written over.
 */
static int
pending(const struct dt_src *s, struct dt_journal *j, uint8_t *buf,
    char *err, size_t esize)
{
	uint64_t k, rel, cnt, to;

	if (!j->buffered)
		return 0;
	if (j->state == DT_J_COPY) {
		if ((k = j->done) >= dt_journal_chunks(j))
			return 0;
		chunk_at(j, k, &rel, &cnt);
		to = j->dst + rel;
	} else if (j->state == DT_J_BACK) {
		if (j->done >= j->total)
			return 0;
		k = j->total - 1 - j->done;
		chunk_at(j, k, &rel, &cnt);
		to = j->src + rel;
	} else
		return 0;
	if (!get_buffer(j, j->state, k, buf, cnt))
		return 0;
	printf("   piece %llu is in the journal: written from there\n",
	    (unsigned long long)k);
	if (j->state == DT_J_COPY && keeps(j, to, cnt) &&
	    put_keep(j, buf + (j->keep - to) * s->secsize, err, esize) == -1)
		return -1;
	if (put_sectors(s, to, cnt, buf, j->keep) == -1)
		return fail(err, esize, "%s: cannot write sectors %llu to %llu: "
		    "%s", s->name, (unsigned long long)to,
		    (unsigned long long)(to + cnt - 1), strerror(errno));
	if (dt_sync(s, err, esize) == -1)
		return -1;
	return dt_journal_state(j, j->state, j->done + 1, j->total, err,
	    esize);
}

/*
 * Copies the chunks that are not at the new place yet. After a stop in a
 * put-back, the chunks that are still at the new place stay, and the copy
 * goes on from there.
 */
int
dt_move_copy(const struct dt_src *s, struct dt_journal *j, char *err,
    size_t esize)
{
	uint64_t n = dt_journal_chunks(j), k, rel, cnt;
	uint8_t *buf;
	int rc = -1;

	if (j->state == DT_J_TABLES)
		return 0;
	if ((buf = malloc((size_t)(j->chunk * j->secsize))) == NULL)
		return fail(err, esize, "%s", "out of memory");
	if (pending(s, j, buf, err, esize) == -1)
		goto done;
	if (j->state == DT_J_BACK && dt_journal_state(j, DT_J_COPY,
	    j->total - j->done, 0, err, esize) == -1)
		goto done;
	for (k = j->done; k < n; k++) {
		chunk_at(j, k, &rel, &cnt);
		if (one_chunk(s, j, DT_J_COPY, k, j->src + rel, j->dst + rel,
		    cnt, buf, k + 1, err, esize) == -1)
			goto done;
		progress("moved", k, n);
	}
	rc = 0;
done:
	free(buf);
	return rc;
}

/*
 * Puts the chunks that are at the new place back at the old place, the
 * last one copied first. The tables did not change: then the move is
 * undone.
 */
int
dt_move_back(const struct dt_src *s, struct dt_journal *j, char *err,
    size_t esize)
{
	uint64_t r, k, rel, cnt;
	uint8_t *buf;
	int rc = -1;

	if (j->state == DT_J_TABLES)
		return fail(err, esize, "%s", "all the data is at the new place, "
		    "and the tables may show it there: the move can only be "
		    "finished");
	if ((buf = malloc((size_t)(j->chunk * j->secsize))) == NULL)
		return fail(err, esize, "%s", "out of memory");
	if (pending(s, j, buf, err, esize) == -1)
		goto done;
	if (j->state == DT_J_COPY && dt_journal_state(j, DT_J_BACK, 0,
	    j->done, err, esize) == -1)
		goto done;
	for (r = j->done; r < j->total; r++) {
		k = j->total - 1 - r;
		chunk_at(j, k, &rel, &cnt);
		if (one_chunk(s, j, DT_J_BACK, k, j->dst + rel, j->src + rel,
		    cnt, buf, r + 1, err, esize) == -1)
			goto done;
		progress("put back", r, j->total);
	}
	rc = 0;
done:
	free(buf);
	return rc;
}

/*
 * A copy: len sectors from sector src of from to sector dst of to, which
 * do not overlap; then the cache flush. The label sector of from is
 * copied as zeros, and that of to is not written.
 */
int
dt_copy_blocks(const struct dt_src *from, uint64_t src, uint64_t fromlabel,
    const struct dt_src *to, uint64_t dst, uint64_t tolabel, uint64_t len,
    char *err, size_t esize)
{
	uint64_t chunk = dt_move_chunk(to->secsize), k, n, cnt;
	uint8_t *buf;
	int rc = -1;

	if ((buf = malloc((size_t)(chunk * to->secsize))) == NULL)
		return fail(err, esize, "%s", "out of memory");
	n = (len + chunk - 1) / chunk;
	for (k = 0; k < n; k++) {
		cnt = len - k * chunk < chunk ? len - k * chunk : chunk;
		if (dt_read(from, src + k * chunk, cnt, buf) == -1) {
			fail(err, esize, "%s: cannot read sectors %llu to %llu: "
			    "%s", from->name, (unsigned long long)(src +
			    k * chunk), (unsigned long long)(src + k * chunk +
			    cnt - 1), strerror(errno));
			goto done;
		}
		blank_label(from, fromlabel, src + k * chunk, cnt, buf);
		if (put_sectors(to, dst + k * chunk, cnt, buf, tolabel) == -1) {
			fail(err, esize, "%s: cannot write sectors %llu to %llu: "
			    "%s", to->name, (unsigned long long)(dst +
			    k * chunk), (unsigned long long)(dst + k * chunk +
			    cnt - 1), strerror(errno));
			goto done;
		}
		progress("copied", k, n);
	}
	rc = dt_sync(to, err, esize);
done:
	free(buf);
	return rc;
}

/* Which part of the disk holds what, for disktool resume. */
int
dt_journal_where(const struct dt_journal *j, char (*out)[DT_INFOLEN],
    int max)
{
	uint64_t n = dt_journal_chunks(j), at, lo, hi;
	char name[16], hs[16], hc[16];
	int k = 0;

#define LINE(...) do {							\
	if (k < max)							\
		snprintf(out[k++], DT_INFOLEN, __VA_ARGS__);		\
} while (0)
	target_name(j, name, sizeof(name));
	dt_human(j->len * j->secsize, hs, sizeof(hs));
	dt_human(j->chunk * j->secsize, hc, sizeof(hc));
	LINE("%s: \"%s\": %s (%s) moves from sector %llu to sector %llu, in "
	    "%llu pieces of %s", j->disk, j->op, name, hs,
	    (unsigned long long)j->src, (unsigned long long)j->dst,
	    (unsigned long long)n, hc);
	switch (j->state) {
	case DT_J_TABLES:
		LINE("%s", "all the pieces are at the new place; the tables "
		    "may still show the old place");
		LINE("%s", "finish: writes the tables, if they still show the "
		    "old place");
		return k;
	case DT_J_BACK:
		at = j->total - j->done;
		LINE("the put-back stopped: %llu of the %llu pieces that were "
		    "copied are back at the old place",
		    (unsigned long long)j->done, (unsigned long long)j->total);
		break;
	default:
		at = j->done;
		LINE("the move stopped: %llu of %llu pieces are copied",
		    (unsigned long long)j->done, (unsigned long long)n);
		break;
	}
	if (at > 0) {
		chunks_span(j, 0, at, &lo, &hi);
		LINE("at the new place: sectors %llu to %llu of %s, in sectors "
		    "%llu to %llu", (unsigned long long)lo,
		    (unsigned long long)(hi - 1), name,
		    (unsigned long long)(j->dst + lo),
		    (unsigned long long)(j->dst + hi - 1));
	}
	if (at < n) {
		chunks_span(j, at, n, &lo, &hi);
		LINE("at the old place: sectors %llu to %llu of %s, in sectors "
		    "%llu to %llu", (unsigned long long)lo,
		    (unsigned long long)(hi - 1), name,
		    (unsigned long long)(j->src + lo),
		    (unsigned long long)(j->src + hi - 1));
	}
	if (j->buffered)
		LINE("%s", "the next piece may be in the journal; it is written "
		    "from there");
	LINE("the tables still show %s at the old place, sector %llu", name,
	    (unsigned long long)j->src);
	LINE("%s", "finish: copies the rest, then writes the tables; back: "
	    "puts the copied pieces back, and the tables stay as they are");
#undef LINE
	return k;
}
