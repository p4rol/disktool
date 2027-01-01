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
 * exec.c: Apply (plan, section 5). For each operation of the queue:
 *
 *  1. read the disk again and check that its tables are what the queue
 *     expects; apply the operation to what was read, which checks again
 *     that nothing it changes is in use;
 *  2. before the first write, save the sectors that the queue can write
 *     (and later /etc/fstab) in a backup folder, with restore.sh;
 *  3. write the MBR or GPT (the backup GPT first), make the kernel read
 *     them again, then write the disklabel;
 *  4. read the tables back: they must be what was written;
 *  5. run newfs, newfs_msdos, newfs_ext2fs or fsck, and look at the new
 *     filesystem's superblock; change /etc/fstab.
 *
 * Any difference or failure stops the queue: nothing more is written.
 */
#include <sys/types.h>
#include <sys/disklabel.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "disktool.h"

#define BACKUPS		"/var/backups/disktool"
#define FSTAB		"/etc/fstab"
#define JOURNAL		"/var/db/disktool/move.journal"
#define MBRCODE		"/usr/mdec/mbr"
#define INSTALLBOOT	"/usr/sbin/installboot"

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
base(const char *path)
{
	const char *s = strrchr(path, '/');

	return s != NULL && s[1] != '\0' ? s + 1 : path;
}

/*
 * The places of one run: the backups of a disk go in /var/backups/disktool
 * (D15), those of an image in IMAGE.disktool next to it. The test build
 * takes both places, and the fstab, from its environment.
 */
void
dt_run_init(struct dt_run *r, const struct dt_disk *d)
{
	char full[PATH_MAX];
	int fd;

	memset(r, 0, sizeof(*r));
	if (d->image) {
		if (realpath(d->name, full) == NULL)
			dt_strlcpy(full, d->name, sizeof(full));
		dt_strlcpy(r->target, full, sizeof(r->target));
		snprintf(r->backups, sizeof(r->backups), "%s.disktool", full);
	} else {
		snprintf(r->target, sizeof(r->target), "/dev/r%sc", d->name);
		dt_strlcpy(r->backups, BACKUPS, sizeof(r->backups));
	}
	dt_strlcpy(r->fstab, FSTAB, sizeof(r->fstab));
	/* The boot code of a new MBR, as fdisk -i and fdisk -g give it. */
	if ((fd = open(MBRCODE, O_RDONLY)) != -1) {
		r->hasmbrcode = read(fd, r->mbrcode, sizeof(r->mbrcode)) ==
		    (ssize_t)sizeof(r->mbrcode);
		close(fd);
	}
	/* The journal of a move: never on what moves (it is not in use). */
	if (d->image)
		snprintf(r->journal, sizeof(r->journal), "%s.disktool/"
		    "move.journal", full);
	else
		dt_strlcpy(r->journal, JOURNAL, sizeof(r->journal));
#ifdef DT_TEST
	if (getenv("DISKTOOL_JOURNAL") != NULL)
		dt_strlcpy(r->journal, getenv("DISKTOOL_JOURNAL"),
		    sizeof(r->journal));
	if (getenv("DISKTOOL_BACKUPS") != NULL)
		dt_strlcpy(r->backups, getenv("DISKTOOL_BACKUPS"),
		    sizeof(r->backups));
	if (getenv("DISKTOOL_FSTAB") != NULL)
		dt_strlcpy(r->fstab, getenv("DISKTOOL_FSTAB"),
		    sizeof(r->fstab));
#endif
}

/*
 * A move of the OpenBSD entry: a check of each letter that holds a
 * filesystem, and installboot when the disk boots by MBR.
 */
static int
area_tools(const struct dt_disk *after, const struct dt_op *op)
{
	int k;

	if (op->bootagain)
		return 1;
	for (k = 0; k < after->npart; k++)
		if (dt_own_letter(&after->part[k]) &&
		    dt_checked_fs(after->part[k].fs.kind))
			return 1;
	return 0;
}

/* What op does beyond the tables: a new filesystem, a check, fstab. */
static int
needs_tools(const struct dt_disk *after, const struct dt_op *op)
{
	const struct dt_part *p;

	switch (op->kind) {
	case DT_OP_FORMAT:
	case DT_OP_CHECK:
	case DT_OP_MOUNT:
	case DT_OP_AUTO:
	case DT_OP_INSTALLBOOT:
	case DT_OP_SOFTRAID:
	case DT_OP_ATTACH:
	case DT_OP_DETACH:
	case DT_OP_RELABEL:
	case DT_OP_UUID:
		return 1;
	case DT_OP_RESIZE:
		return op->was_fs != DT_FS_NONE;
	case DT_OP_MOVE:
		if (op->area)
			return area_tools(after, op);
		return dt_checked_fs(op->was_fs);
	case DT_OP_COPY:
		return dt_checked_fs(op->was_fs);
	case DT_OP_CREATE:
		if (op->letter == 0)
			return (after->outer[op->slot].plan & DT_PLAN_FORMAT) !=
			    0;
		p = &after->part[op->slot];
		return (p->plan & DT_PLAN_FORMAT) || p->mount[0] != '\0';
	default:
		return 0;
	}
}

/*
 * newfs -N of LEN sectors on the whole disk ("c"): it writes nothing.
 * 1: newfs can make that size; 0: it cannot; -1: it did not run.
 */
static int
newfs_fits(const struct dt_disk *d, int kind, uint64_t len)
{
	char dev[300], sz[24];
	char *argv[] = { "/sbin/newfs", "-N", "-O", NULL, "-s", sz, dev,
	    NULL };
	pid_t pid;
	int st, fd;

	snprintf(dev, sizeof(dev), "/dev/r%sc", d->name);
	snprintf(sz, sizeof(sz), "%llu", (unsigned long long)len);
	argv[3] = kind == DT_FS_FFS1 ? "1" : "2";
	fflush(stdout);
	fflush(stderr);
	switch (pid = fork()) {
	case -1:
		return -1;
	case 0:
		if ((fd = open("/dev/null", O_RDWR)) != -1) {
			dup2(fd, STDIN_FILENO);
			dup2(fd, STDOUT_FILENO);
			dup2(fd, STDERR_FILENO);
			if (fd > STDERR_FILENO)
				close(fd);
		}
		execv(argv[0], argv);
		_exit(127);
	}
	while (waitpid(pid, &st, 0) == -1)
		if (errno != EINTR)
			return -1;
	return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

/*
 * newfs cannot make every small FFS: at some sizes (FFS2 up to about 2M,
 * FFS1 up to about 4M, each just over a whole number of cylinder groups)
 * the last group has no room for its inodes, and newfs exits 40, after
 * Apply wrote the tables. So before the first write, newfs -N tries each
 * new FFS of the queue. When a size of 8M fails too, newfs cannot run
 * here, and the check says nothing: Apply then stops at the newfs itself.
 */
static int
ffs_fits(const struct dt_disk *d, const struct dt_op *op, char *err,
    size_t esize)
{
	const struct dt_part *p;
	uint64_t len, mb, ctl, s;
	char h[16], h2[16];
	int kind, i;

	/* The automatic layout: each new FFS, with no size to suggest. */
	for (i = 0; op->kind == DT_OP_AUTO && op->autoletters[i] != '\0';
	    i++) {
		p = &d->part[op->autoletters[i] - 'a'];
		if (!(p->plan & DT_PLAN_FORMAT) ||
		    newfs_fits(d, p->planfs, p->size) != 0)
			continue;
		dt_human(p->size * d->secsize, h, sizeof(h));
		return fail(err, esize, "%s: newfs cannot make %s in %s (%llu "
		    "sectors), the size that the automatic layout gives %c: "
		    "give the OpenBSD partition another size", op->text,
		    dt_fs_name(p->planfs), h, (unsigned long long)p->size,
		    p->letter);
	}
	if (op->kind != DT_OP_CREATE && op->kind != DT_OP_FORMAT)
		return 0;
	if (op->letter != 0) {
		if ((d->part[op->slot].plan & DT_PLAN_FORMAT) == 0)
			return 0;
		kind = d->part[op->slot].planfs;
		len = d->part[op->slot].size;
	} else {
		if ((d->outer[op->slot].plan & DT_PLAN_FORMAT) == 0)
			return 0;
		kind = d->outer[op->slot].planfs;
		len = d->outer[op->slot].size;
	}
	if ((kind != DT_FS_FFS1 && kind != DT_FS_FFS2) ||
	    newfs_fits(d, kind, len) != 0)
		return 0;
	mb = 1048576 / d->secsize;
	ctl = 8 * mb;
	if (ctl > d->nsect)
		ctl = d->nsect;
	if (newfs_fits(d, kind, ctl) != 1)
		return 0;
	/* A size that works, in whole megabytes below LEN. */
	for (s = len / mb * mb, i = 0; s >= mb && i < 8; s -= mb, i++)
		if (newfs_fits(d, kind, s) == 1)
			break;
	dt_human(len * d->secsize, h, sizeof(h));
	if (s < mb || i == 8)
		return fail(err, esize, "%s: newfs cannot make %s in %s "
		    "(%llu sectors): its last cylinder group has no room for "
		    "its inodes; give a larger size", op->text,
		    dt_fs_name(kind), h, (unsigned long long)len);
	dt_human(s * d->secsize, h2, sizeof(h2));
	return fail(err, esize, "%s: newfs cannot make %s in %s (%llu "
	    "sectors): its last cylinder group has no room for its inodes; "
	    "%s (%llu sectors) works", op->text, dt_fs_name(kind), h,
	    (unsigned long long)len, h2, (unsigned long long)s);
}

/*
 * The fstab file of auto: a new file, in a folder that Apply can write.
 * Under unveil(2), a folder that is not unveiled cannot be found.
 */
static int
auto_file(const struct dt_op *op, char *err, size_t esize)
{
	char dir[PATH_MAX], *slash;

	if (op->kind != DT_OP_AUTO || op->fstabfile[0] == '\0')
		return 0;
	if (access(op->fstabfile, F_OK) == 0)
		return fail(err, esize, "%s: %s exists: give a new file",
		    op->text, op->fstabfile);
	dt_strlcpy(dir, op->fstabfile, sizeof(dir));
	if ((slash = strrchr(dir, '/')) != NULL)
		*(slash == dir ? slash + 1 : slash) = '\0';
	if (access(dir, W_OK) == -1)
		return fail(err, esize, "%s: the folder %s cannot be written: %s",
		    op->text, dir, strerror(errno));
	return 0;
}

/* installboot and the boot programs that it copies. */
static int
boot_files(const struct dt_disk *d, const struct dt_op *op, char *err,
    size_t esize)
{
	const char *mbr[] = { INSTALLBOOT, "/usr/mdec/biosboot",
	    "/usr/mdec/boot", NULL };
	const char *efi[] = { INSTALLBOOT, "/usr/mdec/BOOTX64.EFI",
	    "/usr/mdec/BOOTIA32.EFI", NULL };
	const char **f;

	if (op->kind == DT_OP_MOVE && op->bootagain) {
		for (f = mbr; f < mbr + 2; f++)
			if (access(*f, f == mbr ? X_OK : R_OK) == -1)
				return fail(err, esize, "%s: %s: %s", op->text,
				    *f, strerror(errno));
		return 0;
	}
	if (op->kind != DT_OP_INSTALLBOOT)
		return 0;
	for (f = d->table == DT_TAB_GPT ? efi : mbr; *f != NULL; f++)
		if (access(*f, f == mbr || f == efi ? X_OK : R_OK) == -1)
			return fail(err, esize, "%s: %s: %s", op->text, *f,
			    strerror(errno));
	return 0;
}

/*
 * softraid: a disk only; the passphrase file as bioctl takes it (owned by
 * root, S8b), or a terminal for bioctl to ask on; the other disks of the
 * chunks, for the test build.
 */
static int
sr_files(const struct dt_disk *d, const struct dt_op *op, char *err,
    size_t esize)
{
	struct stat st;
	char why[256];
	int i, fd;

	if (op->kind != DT_OP_SOFTRAID && op->kind != DT_OP_ATTACH &&
	    op->kind != DT_OP_DETACH)
		return 0;
	if (d->image)
		return fail(err, esize, "%s: %s is an image: softraid volumes "
		    "are made of disks (attach the image with vnconfig(8))",
		    op->text, d->name);
	if (op->passfile[0] != '\0') {
		if (stat(op->passfile, &st) == -1)
			return fail(err, esize, "%s: %s: %s", op->text,
			    op->passfile, strerror(errno));
		if (!S_ISREG(st.st_mode) || st.st_uid != 0 ||
		    (st.st_mode & 077) != 0)
			return fail(err, esize, "%s: %s must be a file owned by "
			    "root, with no access for group and others "
			    "(bioctl -p)", op->text, op->passfile);
	} else if (op->level == 'C' && op->kind != DT_OP_DETACH) {
		if ((fd = open("/dev/tty", O_RDWR)) == -1)
			return fail(err, esize, "%s: there is no terminal for "
			    "bioctl to ask for the passphrase on: give "
			    "passfile=", op->text);
		close(fd);
	}
	for (i = 1; i < op->nchunk; i++)
		if (op->chunk[i].disk[0] != '\0' &&
		    dt_allowed(op->chunk[i].disk, why, sizeof(why)) == -1)
			return fail(err, esize, "%s: %s", op->text, why);
	return 0;
}

/*
 * Checks the whole queue before anything is written: each step can be
 * built, each new FFS can be made (ffs_fits), and an image gets only
 * table changes (newfs and fsck need a disk device; attach the image
 * with vnconfig(8) for them).
 */
int
dt_apply_check(const struct dt_disk *base, const struct dt_queue *q,
    char *err, size_t esize)
{
	struct dt_disk *cur = NULL, *prev = NULL;
	struct dt_gptbuf g;
	struct dt_op op;
	uint8_t *s0;
	char why[256];
	int i, rc = 0;

	if ((cur = malloc(sizeof(*cur))) == NULL ||
	    (prev = malloc(sizeof(*prev))) == NULL ||
	    (s0 = malloc(base->secsize)) == NULL) {
		free(cur);
		free(prev);
		return fail(err, esize, "%s", "out of memory");
	}
	*cur = *base;
	dt_disk_check(cur);
	for (i = 0; i < q->n && rc == 0; i++) {
		*prev = *cur;
		op = q->op[i];
		if (dt_op_apply(cur, &op, why, sizeof(why)) == -1) {
			rc = fail(err, esize, "%s: %s", op.text, why);
			break;
		}
		if ((rc = sr_files(base, &op, err, esize)) != 0)
			break;
		if (base->image && needs_tools(cur, &op)) {
			rc = fail(err, esize, "%s: %s is an image: Apply writes "
			    "only its tables. Give fs=none and no mount point, "
			    "or attach it with vnconfig(8) and apply to the vnd",
			    op.text, base->name);
			break;
		}
		if (!base->image && (rc = ffs_fits(cur, &op, err, esize)) != 0)
			break;
		if (!base->image && (rc = auto_file(&op, err, esize)) != 0)
			break;
		if (!base->image && (rc = boot_files(cur, &op, err, esize)) != 0)
			break;
		if (dt_outer_equal(cur, prev, why, sizeof(why)))
			continue;
		dt_new_ids(cur);
		if (cur->table == DT_TAB_GPT) {
			if (dt_gpt_build(cur, &g, why, sizeof(why)) == -1)
				rc = fail(err, esize, "%s: %s", op.text, why);
			dt_gpt_free(&g);
		} else if (dt_mbr_build(cur, NULL, s0, why, sizeof(why)) == -1)
			rc = fail(err, esize, "%s: %s", op.text, why);
	}
	free(cur);
	free(prev);
	free(s0);
	return rc;
}

/* Backups. */

static int
range_add(struct dt_backup *b, const char *file, uint64_t first,
    uint64_t count)
{
	struct dt_range *r;
	uint64_t end;
	int i;

	if (count == 0 || first >= b->nsect)
		return 0;
	if (count > b->nsect - first)
		count = b->nsect - first;
	for (i = 0; i < b->nrange; i++) {
		r = &b->r[i];
		if (strcmp(r->file, file) != 0)
			continue;
		end = r->first + r->count;
		if (first + count > end)
			end = first + count;
		if (first < r->first)
			r->first = first;
		r->count = end - r->first;
		return 0;
	}
	if (b->nrange >= DT_MAXRANGE)
		return -1;
	r = &b->r[b->nrange++];
	dt_strlcpy(r->file, file, sizeof(r->file));
	r->first = first;
	r->count = count;
	r->step = 0;
	r->times = 1;
	return 0;
}

/*
 * A range that repeats: times pieces of count sectors from first, step
 * sectors apart (the copies of an ext2 superblock with no sparse_super).
 * The pieces that pass the end of the disk are left out.
 */
static int
range_add_step(struct dt_backup *b, const char *file, uint64_t first,
    uint64_t count, uint64_t step, uint64_t times)
{
	struct dt_range *r;

	if (count == 0 || step < count || first >= b->nsect)
		return 0;
	if (times > (b->nsect - first + step - 1) / step)
		times = (b->nsect - first + step - 1) / step;
	while (times > 0 && first + (times - 1) * step + count > b->nsect)
		times--;
	if (times <= 1)
		return range_add(b, file, first, count);
	if (b->nrange >= DT_MAXRANGE || times > DT_MAXTIMES)
		return -1;
	r = &b->r[b->nrange++];
	dt_strlcpy(r->file, file, sizeof(r->file));
	r->first = first;
	r->count = count;
	r->step = step;
	r->times = times;
	return 0;
}

/* The sector of piece k of range r. */
static uint64_t
piece_at(const struct dt_range *r, uint64_t k)
{
	return r->first + k * r->step;
}

/*
 * The sectors that hold the label of the filesystem at off (relabel, spike
 * P2): its first 4K (the FAT boot sector and the ext2 superblock), and the
 * root folder of a FAT, which holds the label too.
 */
static int
label_ranges(const struct dt_src *s, uint64_t off, uint64_t len,
    struct dt_backup *b)
{
	uint8_t *bs;
	uint32_t bps, spc, res, nfats, rootents, fatsz, rootclus;
	uint64_t first, count, byte;
	char name[40];
	int rc;

	count = (4096 + s->secsize - 1) / s->secsize;
	snprintf(name, sizeof(name), "fs-%llu.bin", (unsigned long long)off);
	if (range_add(b, name, off, count < len ? count : len) == -1)
		return -1;
	if ((bs = malloc(s->secsize)) == NULL)
		return -1;
	rc = dt_read(s, off, 1, bs);
	bps = dt_le16(bs + 11);
	spc = bs[13];
	res = dt_le16(bs + 14);
	nfats = bs[16];
	rootents = dt_le16(bs + 17);
	fatsz = dt_le16(bs + 22) ? dt_le16(bs + 22) : dt_le32(bs + 36);
	rootclus = dt_le32(bs + 44);
	if (rc == -1 || !((bs[0] == 0xeb && bs[2] == 0x90) || bs[0] == 0xe9) ||
	    bps < 512 || bps > 4096 || spc == 0 || nfats == 0) {
		free(bs);
		return 0;
	}
	free(bs);
	/* FAT12 and FAT16 have a root folder of their own; FAT32 a cluster. */
	byte = (uint64_t)(res + (uint64_t)nfats * fatsz) * bps;
	if (rootents != 0)
		count = ((uint64_t)rootents * 32 + bps - 1) / bps;
	else {
		byte += (uint64_t)(rootclus >= 2 ? rootclus - 2 : 0) * spc * bps;
		count = spc;
	}
	first = off + byte / s->secsize;
	count = (count * bps + s->secsize - 1) / s->secsize;
	if (first >= off + len)
		return 0;
	if (count > off + len - first)
		count = off + len - first;
	snprintf(name, sizeof(name), "fs-%llu.bin", (unsigned long long)first);
	return range_add(b, name, first, count);
}

/*
 * The sectors that tune2fs -U changes (spike U1): the first 4K of the
 * filesystem, and each copy of the superblock, 1K at the start of a block
 * group. With sparse_super the copies are in groups 1 and the powers of
 * 3, 5 and 7; with sparse_super2 in the two groups that the superblock
 * names; with neither, in each group, at the same distance: one range
 * that repeats. For a FAT, mlabel -n changes what relabel does (U0).
 */
static int
uuid_ranges(const struct dt_src *s, uint64_t off, uint64_t len, int kind,
    struct dt_backup *b)
{
	const uint64_t pow[3] = { 3, 5, 7 };
	uint8_t *buf, *sb;
	uint64_t bsize, blocks, first, bpg, groups, g, byte, at, count, step;
	uint32_t compat, rocompat, incompat;
	char name[40];
	int i, rc = 0;

	if (kind != DT_FS_EXT2)
		return label_ranges(s, off, len, b);
	count = (4096 + s->secsize - 1) / s->secsize;
	snprintf(name, sizeof(name), "fs-%llu.bin", (unsigned long long)off);
	if (range_add(b, name, off, count < len ? count : len) == -1)
		return -1;
	if ((buf = malloc(s->secsize > 4096 ? s->secsize : 4096)) == NULL)
		return -1;
	if (dt_read(s, off, 4096 / s->secsize ? 4096 / s->secsize : 1,
	    buf) == -1 || dt_le16(buf + 1024 + 56) != 0xef53) {
		free(buf);
		return 0;
	}
	sb = buf + 1024;
	bsize = 1024ULL << (dt_le32(sb + 24) > 6 ? 0 : dt_le32(sb + 24));
	blocks = dt_le32(sb + 4);
	first = dt_le32(sb + 20);
	bpg = dt_le32(sb + 32);
	compat = dt_le32(sb + 92);
	incompat = dt_le32(sb + 96);
	rocompat = dt_le32(sb + 100);
	if (incompat & 0x80)
		blocks |= (uint64_t)dt_le32(sb + 0x150) << 32;
	free(buf);
	if (bpg == 0 || blocks <= first)
		return 0;
	groups = (blocks - first + bpg - 1) / bpg;
	/* The copy in group g: byte (first + g * bpg) * bsize. */
#define COPY_AT(g)	(((first + (g) * bpg) * bsize))
#define ADD_COPY(g) do {						\
	byte = COPY_AT(g);						\
	at = off + byte / s->secsize;					\
	count = (byte % s->secsize + 1024 + s->secsize - 1) / s->secsize;	\
	snprintf(name, sizeof(name), "sb-%llu.bin", (unsigned long long)at); \
	if (at + count <= off + len && range_add(b, name, at, count) == -1) \
		rc = -1;						\
} while (0)
	if (compat & 0x200) {			/* sparse_super2 */
		for (i = 0; i < 2; i++) {
			g = dt_le32(sb + 0x24c + 4 * i);
			if (g > 0 && g < groups)
				ADD_COPY(g);
		}
	} else if (rocompat & 0x1) {		/* sparse_super */
		if (groups > 1)
			ADD_COPY(1);
		for (i = 0; i < 3; i++)
			for (g = pow[i]; g < groups; g *= pow[i])
				ADD_COPY(g);
	} else if (groups > 1) {
		byte = COPY_AT(1);
		at = off + byte / s->secsize;
		count = (byte % s->secsize + 1024 + s->secsize - 1) /
		    s->secsize;
		step = bpg * bsize / s->secsize;
		snprintf(name, sizeof(name), "sb-%llu-copies.bin",
		    (unsigned long long)at);
		if (step * s->secsize != bpg * bsize || range_add_step(b, name,
		    at, count, step, groups - 1) == -1)
			rc = -1;
	}
#undef ADD_COPY
#undef COPY_AT
	return rc;
}

/* The sectors that the tables of d take: -1 when there is no room. */
static int
ranges_of(const struct dt_disk *d, struct dt_backup *b)
{
	const struct dt_outer *o;
	uint64_t ent;
	char name[40];
	int i;

	range_add(b, "mbr.bin", 0, 1);
	if (d->table == DT_TAB_GPT) {
		ent = ((uint64_t)(d->gpt_nent ? d->gpt_nent : DT_GPT_NENT) *
		    (d->gpt_entsize ? d->gpt_entsize : DT_GPT_ENTSIZE) +
		    d->secsize - 1) / d->secsize;
		range_add(b, "gpt-primary.bin", 1, (d->gpt_partlba > 1 ?
		    d->gpt_partlba : 2) - 1 + ent);
		/* By its place: gpt-fix-end moves it. */
		snprintf(name, sizeof(name), "gpt-backup-%llu.bin",
		    (unsigned long long)d->gpt_alt);
		if (d->gpt_alt >= ent && d->gpt_alt < d->nsect)
			range_add(b, name, d->gpt_alt - ent, ent + 1);
	}
	if (d->haslabel) {
		snprintf(name, sizeof(name), "label-%llu.bin",
		    (unsigned long long)d->labelsect);
		range_add(b, name, d->labelsect, 1);
	} else if (d->table != DT_TAB_NONE && d->obsd >= 0) {
		/* An old disklabel there gets zeros (clear_old_label). */
		ent = d->outer[d->obsd].start + DOS_LABELSECTOR;
		snprintf(name, sizeof(name), "label-%llu.bin",
		    (unsigned long long)ent);
		range_add(b, name, ent, 1);
	}
	/* The extended boot records, where they are and where they go. */
	for (i = 0; d->table == DT_TAB_MBR && i < d->nouter; i++) {
		o = &d->outer[i];
		if (!o->extended && !dt_logical(d, i))
			continue;
		snprintf(name, sizeof(name), "ebr-%llu.bin",
		    (unsigned long long)o->ebr);
		if (range_add(b, name, o->ebr, 1) == -1)
			return -1;
	}
	return 0;
}

static int
write_file(const char *dir, const char *file, const void *buf, size_t len,
    int mode)
{
	char path[PATH_MAX];
	int fd;

	snprintf(path, sizeof(path), "%s/%s", dir, file);
	if ((fd = open(path, O_WRONLY | O_CREAT | O_EXCL, mode)) == -1)
		return -1;
	if (write(fd, buf, len) != (ssize_t)len || fsync(fd) == -1) {
		close(fd);
		return -1;
	}
	return close(fd);
}

/* restore.sh: puts the sectors back with dd(1), and the label with
 * disklabel(8), with no disktool. */
static int
write_script(const struct dt_run *r, const struct dt_backup *b,
    const char *stamp, int has_text)
{
	char *s;
	size_t n = 0, size = 32768;
	int i, rc;

	if ((s = malloc(size)) == NULL)
		return -1;
#define ADD(...) do {							\
	if (n < size)							\
		n += snprintf(s + n, size - n, __VA_ARGS__);		\
} while (0)
	ADD("#!/bin/sh\n");
	ADD("# restore.sh [%s]: puts back the tables of %s as they were "
	    "on %s,\n# before disktool %s wrote to %s. Run it as root. "
	    "\"disktool restore\" does\n# the same, and also makes the "
	    "kernel read the tables again.\n", b->image ? "image" : "disk",
	    b->disk, stamp, DT_VERSION, b->image ? "it" : "the disk");
	ADD("set -e\ncd \"$(dirname \"$0\")\"\n");
	if (b->image) {
		ADD("dev=${1:-%s}\n", r->target);
		ADD("size=$(stat -f %%z \"$dev\")\n");
		ADD("if [ \"$size\" != %llu ]; then\n", (unsigned long long)
		    (b->nsect * b->secsize));
	} else {
		ADD("disk=${1:-%s}\ndev=/dev/r${disk}c\n", b->disk);
		ADD("size=$(disklabel \"$disk\" | sed -n 's/^total sectors: "
		    "//p')\n");
		ADD("if [ \"$size\" != %llu ]; then\n",
		    (unsigned long long)b->nsect);
	}
	ADD("\techo \"restore.sh: $dev is not the disk of this backup "
	    "(%llu sectors of %u bytes)\" >&2\n\texit 1\nfi\n",
	    (unsigned long long)b->nsect, b->secsize);
	/* The backup GPT first, the MBR and label last (plan, 5.2). */
	for (i = b->nrange - 1; i >= 0; i--) {
		if (b->r[i].times <= 1) {
			ADD("dd if=%s of=\"$dev\" bs=%u seek=%llu conv=notrunc "
			    "2>/dev/null\n", b->r[i].file, b->secsize,
			    (unsigned long long)b->r[i].first);
			continue;
		}
		ADD("i=0\nwhile [ $i -lt %llu ]; do\n", (unsigned long long)
		    b->r[i].times);
		ADD("\tdd if=%s of=\"$dev\" bs=%u skip=$((i * %llu)) "
		    "seek=$((%llu + i * %llu)) count=%llu conv=notrunc "
		    "2>/dev/null\n", b->r[i].file, b->secsize,
		    (unsigned long long)b->r[i].count,
		    (unsigned long long)b->r[i].first,
		    (unsigned long long)b->r[i].step,
		    (unsigned long long)b->r[i].count);
		ADD("\ti=$((i + 1))\ndone\n");
	}
	if (!b->image && has_text)
		ADD("disklabel -R \"$disk\" label.txt\n");
	else if (!b->image)
		ADD("echo \"restore.sh: there was no disklabel; the kernel "
		    "sees the old tables at the next boot\"\n");
	ADD("echo \"restore.sh: done\"\n");
#undef ADD
	rc = n < size ? write_file(r->dir, "restore.sh", s, n, 0700) : -1;
	free(s);
	return rc;
}

/*
 * Saves the ranges of b from s in a new folder of r->backups, with the
 * list ("sectors"), label.txt (l, if not NULL) and restore.sh.
 */
static int
save_backup(struct dt_run *r, const struct dt_src *s, struct dt_backup *b,
    const struct disklabel *l, const char *why, char *err, size_t esize)
{
	char stamp[32], date[40], *text, name[64];
	struct stat st;
	struct tm tm;
	time_t now;
	uint8_t *buf;
	uint64_t piece, t;
	size_t n;
	int i, k;

	if (mkdir(r->backups, 0700) == -1 && errno != EEXIST)
		return fail(err, esize, "%s: %s", r->backups, strerror(errno));
	now = time(NULL);
	gmtime_r(&now, &tm);
	strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%SZ", &tm);
	strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S UTC", &tm);
	if (b->duid[0] != '\0')
		dt_strlcpy(name, b->duid, sizeof(name));
	else
		dt_strlcpy(name, base(b->disk), sizeof(name));
	for (k = 1; k < 100; k++) {
		if (k == 1)
			snprintf(r->dir, sizeof(r->dir), "%s/%s.%s",
			    r->backups, name, stamp);
		else
			snprintf(r->dir, sizeof(r->dir), "%s/%s.%s.%d",
			    r->backups, name, stamp, k);
		if (mkdir(r->dir, 0700) == 0)
			break;
		/*
		 * restore unveils its DIR read-only: when this name is DIR,
		 * mkdir gives EACCES, not EEXIST.
		 */
		if (errno != EEXIST && !(errno == EACCES &&
		    stat(r->dir, &st) == 0)) {
			fail(err, esize, "%s: %s", r->dir, strerror(errno));
			r->dir[0] = '\0';
			return -1;
		}
	}
	if (k == 100) {
		r->dir[0] = '\0';
		return fail(err, esize, "%s: no free name", r->backups);
	}
	for (i = 0; i < b->nrange; i++) {
		piece = b->r[i].count * b->secsize;
		if ((buf = malloc(piece * b->r[i].times)) == NULL)
			return fail(err, esize, "%s", "out of memory");
		for (t = 0; t < b->r[i].times; t++)
			if (dt_read(s, piece_at(&b->r[i], t), b->r[i].count,
			    buf + t * piece) == -1)
				break;
		if (t < b->r[i].times || write_file(r->dir, b->r[i].file,
		    buf, piece * b->r[i].times, 0600) == -1) {
			free(buf);
			return fail(err, esize, "backup of sectors %llu to %llu "
			    "in %s: %s", (unsigned long long)piece_at(&b->r[i],
			    t < b->r[i].times ? t : 0),
			    (unsigned long long)(piece_at(&b->r[i],
			    t < b->r[i].times ? t : 0) + b->r[i].count - 1),
			    r->dir, strerror(errno));
		}
		free(buf);
	}
	if ((text = malloc(16384)) == NULL)
		return fail(err, esize, "%s", "out of memory");
	if (l != NULL) {
		dt_label_text(l, r->target, text, 16384);
		if (write_file(r->dir, "label.txt", text, strlen(text),
		    0600) == -1) {
			free(text);
			return fail(err, esize, "%s/label.txt: %s", r->dir,
			    strerror(errno));
		}
	}
	n = (size_t)snprintf(text, 16384, "# disktool %s: the tables of %s %s,"
	    " %s\ndisk %s\nimage %d\nsecsize %u\nsectors %llu\nduid %s\n",
	    DT_VERSION, b->disk, why, date, b->disk, b->image, b->secsize,
	    (unsigned long long)b->nsect, b->duid[0] != '\0' ? b->duid : "-");
	for (i = 0; i < b->nrange && n < 16384; i++) {
		n += (size_t)snprintf(text + n, 16384 - n, "range %s %llu %llu",
		    b->r[i].file, (unsigned long long)b->r[i].first,
		    (unsigned long long)b->r[i].count);
		if (n < 16384 && b->r[i].times > 1)
			n += (size_t)snprintf(text + n, 16384 - n, " %llu %llu",
			    (unsigned long long)b->r[i].step,
			    (unsigned long long)b->r[i].times);
		if (n < 16384)
			n += (size_t)snprintf(text + n, 16384 - n, "\n");
	}
	if (n >= 16384 || write_file(r->dir, "sectors", text, n, 0600) ==
	    -1 || write_script(r, b, date, l != NULL) == -1) {
		free(text);
		return fail(err, esize, "%s: cannot write the list of the "
		    "backup: %s", r->dir, strerror(errno));
	}
	free(text);
	printf("   backup: %s\n   (to put it back: disktool restore %s)\n",
	    r->dir, r->dir);
	return 0;
}

/* The label as it is now, for label.txt; NULL when there is none. */
static const struct disklabel *
label_now(const struct dt_src *s, const struct dt_disk *d,
    struct disklabel *l)
{
	uint8_t *buf;
	int rc;

	if (!d->haslabel)
		return NULL;
	if (!s->image)
		return dt_getlabel(s, l) == 0 ? l : NULL;
	if ((buf = malloc(s->secsize)) == NULL)
		return NULL;
	rc = dt_read(s, d->labelsect, 1, buf) == 0 &&
	    dt_label_parse(buf, s->secsize, l) == 0;
	free(buf);
	return rc ? l : NULL;
}

/*
 * The backup before the first write of a queue: every sector that the
 * tables take in the disk as it is, and in the disk after each operation.
 */
static int
backup_queue(struct dt_run *r, const struct dt_src *s,
    const struct dt_disk *now, const struct dt_queue *q, char *err,
    size_t esize)
{
	struct dt_backup b;
	struct dt_disk *cur;
	struct disklabel l;
	struct dt_op op;
	char why[256];
	int i;

	if (r->dir[0] != '\0')
		return 0;
	memset(&b, 0, sizeof(b));
	dt_strlcpy(b.disk, now->image ? r->target : now->name, sizeof(b.disk));
	b.image = now->image;
	b.secsize = now->secsize;
	b.nsect = now->nsect;
	if (now->haslabel)
		dt_strlcpy(b.duid, now->duid, sizeof(b.duid));
	if ((cur = malloc(sizeof(*cur))) == NULL)
		return fail(err, esize, "%s", "out of memory");
	*cur = *now;
	if (ranges_of(cur, &b) == -1) {
		free(cur);
		return fail(err, esize, "the backup has room for %d pieces of "
		    "the disk, and the tables need more", DT_MAXRANGE);
	}
	for (i = 0; i < q->n; i++) {
		op = q->op[i];
		if (dt_op_apply(cur, &op, why, sizeof(why)) == -1)
			break;
		if (ranges_of(cur, &b) == -1 || (op.kind == DT_OP_RELABEL &&
		    label_ranges(s, op.off, op.len, &b) == -1) ||
		    (op.kind == DT_OP_UUID && uuid_ranges(s, op.off, op.len,
		    op.was_fs, &b) == -1)) {
			free(cur);
			return fail(err, esize, "%s: the backup has room for %d "
			    "pieces of the disk, and the queue needs more",
			    op.text, DT_MAXRANGE);
		}
	}
	free(cur);
	return save_backup(r, s, &b, label_now(s, now, &l), "before Apply",
	    err, esize);
}

/* Table writes. */

/*
 * A new OpenBSD entry: an old disklabel in its label sector would show
 * through it, and the disk would not be as the queue expects. Zeros go
 * over that sector before the entry is written; the backup holds it.
 */
static int
clear_old_label(const struct dt_src *s, const struct dt_disk *next,
    char *err, size_t esize)
{
	struct disklabel dl;
	uint8_t *buf;
	uint64_t sect;
	size_t len;
	char id[17];
	int k, rc = -1;

	sect = next->outer[next->obsd].start + DOS_LABELSECTOR;
	if (sect >= s->nsect)
		return 0;
	if ((buf = calloc(1, s->secsize)) == NULL)
		return fail(err, esize, "%s", "out of memory");
	if (dt_read(s, sect, 1, buf) == -1) {
		fail(err, esize, "%s: cannot read sector %llu", s->name,
		    (unsigned long long)sect);
		goto done;
	}
	memset(&dl, 0, sizeof(dl));
	len = s->secsize - LABELOFFSET;
	memcpy(&dl, buf + LABELOFFSET, len < sizeof(dl) ? len : sizeof(dl));
	if (dl.d_magic != DISKMAGIC || dl.d_magic2 != DISKMAGIC) {
		rc = 0;
		goto done;
	}
	for (k = 0; k < 8; k++)
		snprintf(id + 2 * k, 3, "%02x", dl.d_uid[k]);
	memset(buf, 0, s->secsize);
	if (dt_write(s, sect, 1, buf) == -1 || fsync(s->fd) == -1) {
		fail(err, esize, "%s: sector %llu cannot be written: %s",
		    s->name, (unsigned long long)sect, strerror(errno));
		goto done;
	}
	printf("   disklabel: wrote zeros over an old disklabel in sector %llu "
	    "(duid %s)\n", (unsigned long long)sect, id);
	rc = 0;
done:
	free(buf);
	return rc;
}

/*
 * Does the 0xEE entry of a protective MBR cover the disk to its end? On a
 * disk that has grown, it ends at the old end.
 */
static int
covers(const uint8_t *s0, uint64_t nsect)
{
	const uint8_t *p;
	uint32_t want = nsect - 1 > 0xffffffffULL ? 0xffffffffU :
	    (uint32_t)(nsect - 1);
	int i;

	for (i = 0; i < 4; i++) {
		p = s0 + 446 + 16 * i;
		if (p[4] == 0xee)
			return dt_le32(p + 12) == want;
	}
	return 0;
}

/*
 * init none: zeros over the table, which has no entries (D27). The backup
 * GPT goes first and sector 0 last, as a new table is written the other
 * way round.
 */
static int
zero_outer(const struct dt_src *s, const struct dt_disk *now, char *err,
    size_t esize)
{
	uint64_t from[2], count[2], k, ent;
	uint8_t *z;
	int i, n = 0;

	if ((z = calloc(1, s->secsize)) == NULL)
		return fail(err, esize, "%s", "out of memory");
	if (now->table == DT_TAB_GPT) {
		ent = dt_gpt_entsect(now);
		from[n] = now->gpt_alt - ent;
		count[n++] = ent + 1;
		from[n] = 1;
		count[n++] = now->gpt_partlba + ent - 1;
	}
	for (i = 0; i < n; i++) {
		for (k = 0; k < count[i]; k++)
			if (from[i] + k >= s->nsect ||
			    dt_write(s, from[i] + k, 1, z) == -1) {
				free(z);
				return fail(err, esize, "%s: sector %llu cannot "
				    "be written: %s", s->name, (unsigned long long)
				    (from[i] + k), strerror(errno));
			}
		printf("   GPT: wrote zeros over the %s GPT (sectors %llu to "
		    "%llu)\n", i == 0 ? "backup" : "primary",
		    (unsigned long long)from[i],
		    (unsigned long long)(from[i] + count[i] - 1));
	}
	if (dt_write(s, 0, 1, z) == -1 || fsync(s->fd) == -1) {
		free(z);
		return fail(err, esize, "%s: sector 0 cannot be written: %s",
		    s->name, strerror(errno));
	}
	printf("   %s: wrote zeros over sector 0\n", now->table == DT_TAB_GPT ?
	    "GPT: the protective MBR" : "MBR");
	free(z);
	return 0;
}

/*
 * The EBRs of next that are not on the disk as they should be (Phase 15).
 * The ones that the chain on the disk does not reach go first, then the
 * others from the end of the chain back, and sector 0 after them: so the
 * chain on the disk is whole after each write.
 */
static int
write_ebrs(const struct dt_src *s, const struct dt_disk *now,
    const struct dt_disk *next, char *err, size_t esize)
{
	uint8_t *old, *buf;
	uint64_t sect;
	int k, n, pass, rc = -1;

	if (dt_ext_slot(next) == -1)
		return 0;
	/* The operations do not change a bad chain: it stays as it is. */
	if (now->table == DT_TAB_MBR && dt_ext_slot(now) != -1 &&
	    dt_logical_bad(now) != NULL)
		return 0;
	if ((old = malloc(s->secsize)) == NULL ||
	    (buf = malloc(s->secsize)) == NULL) {
		free(old);
		return fail(err, esize, "%s", "out of memory");
	}
	for (n = 0; dt_ebr_build(next, n, NULL, NULL, buf, &sect) == 0; n++)
		;
	for (pass = 0; pass < 2; pass++)
		for (k = n - 1; k >= 0; k--) {
			(void)dt_ebr_build(next, k, NULL, NULL, buf, &sect);
			if ((pass == 0) == dt_ebr_in(now, sect))
				continue;
			if (sect >= s->nsect || dt_read(s, sect, 1, old) == -1) {
				fail(err, esize, "%s: cannot read sector %llu",
				    s->name, (unsigned long long)sect);
				goto done;
			}
			(void)dt_ebr_build(next, k, now, old, buf, &sect);
			if (memcmp(old, buf, s->secsize) == 0)
				continue;
			if (dt_write(s, sect, 1, buf) == -1 || fsync(s->fd) ==
			    -1) {
				fail(err, esize, "%s: the extended boot record in "
				    "sector %llu cannot be written: %s", s->name,
				    (unsigned long long)sect, strerror(errno));
				goto done;
			}
			printf("   MBR: wrote the extended boot record in sector "
			    "%llu\n", (unsigned long long)sect);
		}
	rc = 0;
done:
	free(old);
	free(buf);
	return rc;
}

static int
write_outer(const struct dt_src *s, const struct dt_disk *now,
    const struct dt_disk *next, const uint8_t *code, char *err, size_t esize)
{
	struct dt_gptbuf g;
	uint8_t *old, *s0;
	const char *why;
	uint64_t zap[2];
	int rc = -1, i;

	if (next->table == DT_TAB_NONE)
		return zero_outer(s, now, err, esize);
	if ((old = malloc(s->secsize)) == NULL ||
	    (s0 = malloc(s->secsize)) == NULL) {
		free(old);
		return fail(err, esize, "%s", "out of memory");
	}
	if (dt_read(s, 0, 1, old) == -1) {
		fail(err, esize, "%s: cannot read sector 0", s->name);
		goto done;
	}
	if (next->table == DT_TAB_GPT) {
		if (dt_gpt_build(next, &g, err, esize) == -1)
			goto done;
		if (dt_write(s, g.bentlba, g.entsect, g.ents) == -1 ||
		    dt_write(s, g.balt, 1, g.bak) == -1 || fsync(s->fd) == -1) {
			fail(err, esize, "%s: the backup GPT cannot be written: "
			    "%s", s->name, strerror(errno));
			dt_gpt_free(&g);
			goto done;
		}
		printf("   GPT: wrote the backup entries and header (sectors "
		    "%llu to %llu)\n", (unsigned long long)g.bentlba,
		    (unsigned long long)g.balt);
		if (dt_write(s, g.pentlba, g.entsect, g.ents) == -1 ||
		    dt_write(s, 1, 1, g.pri) == -1 || fsync(s->fd) == -1) {
			fail(err, esize, "%s: the primary GPT cannot be written "
			    "(the backup GPT is written): %s", s->name,
			    strerror(errno));
			dt_gpt_free(&g);
			goto done;
		}
		printf("   GPT: wrote the primary header and entries (sectors 1 "
		    "to %llu)\n", (unsigned long long)(g.pentlba + g.entsect -
		    1));
		dt_gpt_free(&g);
		if (now->table == DT_TAB_GPT && dt_mbr_valid(old) &&
		    dt_mbr_protective(old, s->nsect, &why) &&
		    covers(old, s->nsect)) {
			rc = 0;
			goto done;
		}
	}
	if (next->table == DT_TAB_MBR && write_ebrs(s, now, next, err,
	    esize) == -1)
		goto done;
	if (dt_mbr_build(next, old, s0, err, esize) == -1)
		goto done;
	if (code != NULL)
		memcpy(s0, code, 446);
	/* A change of logical entries only: sector 0 stays as it is. */
	if (next->table == DT_TAB_MBR && now->table == DT_TAB_MBR &&
	    memcmp(s0, old, s->secsize) == 0) {
		rc = 0;
		goto done;
	}
	if (dt_write(s, 0, 1, s0) == -1 || fsync(s->fd) == -1) {
		fail(err, esize, "%s: sector 0 cannot be written: %s", s->name,
		    strerror(errno));
		goto done;
	}
	printf("   %s: wrote sector 0%s\n", next->table == DT_TAB_GPT ?
	    "GPT: the protective MBR" : "MBR", code != NULL ?
	    ", with the boot code of " MBRCODE : "");
	/* A GPT with no entries became an MBR: its headers go, as fdisk -i. */
	if (now->table == DT_TAB_GPT && next->table == DT_TAB_MBR) {
		memset(s0, 0, s->secsize);
		zap[0] = 1;
		zap[1] = now->gpt_alt;
		for (i = 0; i < 2; i++)
			if (zap[i] > 0 && zap[i] < s->nsect &&
			    dt_write(s, zap[i], 1, s0) == -1) {
				fail(err, esize, "%s: sector %llu cannot be "
				    "written: %s", s->name, (unsigned long long)
				    zap[i], strerror(errno));
				goto done;
			}
		printf("   cleared the old GPT headers (sectors 1 and %llu)\n",
		    (unsigned long long)now->gpt_alt);
	}
	rc = 0;
done:
	free(old);
	free(s0);
	return rc;
}

static int
write_label(const struct dt_src *s, const struct dt_disk *now,
    const struct dt_disk *next, char *err, size_t esize)
{
	struct disklabel l;
	uint8_t *buf;
	int rc;

	if (!s->image) {
		if (dt_getlabel(s, &l) == -1)
			return fail(err, esize, "%s: DIOCGDINFO: %s", s->name,
			    strerror(errno));
	} else if (now->haslabel && (now->labelsect == next->labelsect ||
	    !next->newlabel)) {
		/* The label that is there: also when it moves (Phase 14). */
		if ((buf = malloc(s->secsize)) == NULL)
			return fail(err, esize, "%s", "out of memory");
		rc = dt_read(s, now->labelsect, 1, buf) == 0 &&
		    dt_label_parse(buf, s->secsize, &l) == 0;
		free(buf);
		if (!rc)
			return fail(err, esize, "%s: the label in sector %llu "
			    "cannot be read", s->name,
			    (unsigned long long)now->labelsect);
	} else
		dt_label_default(next, &l);
	dt_label_fill(next, &l);
	if (dt_putlabel(s, next->labelsect, &l, err, esize) == -1)
		return -1;
	printf("   disklabel: wrote the label in sector %llu%s\n",
	    (unsigned long long)next->labelsect, now->haslabel ? "" :
	    ", with a new duid");
	return 0;
}

/* Filesystem steps. */

/* The signal that stopped the last command of run, or 0. */
static int run_signal;
/* The exit code of the last command of run, or -1. */
static int run_exit;

/*
 * The tools of the e2fsprogs package, when it is installed: check uses
 * e2fsck in place of fsck_ext2fs (see run_fsck), and resize of ext2 needs
 * resize2fs and e2fsck. DISKTOOL_E2FSPROGS=none: never (for the tests).
 */
static const char *
e2fsprogs(const char *path)
{
	const char *e = getenv("DISKTOOL_E2FSPROGS");

	if (e != NULL && strcmp(e, "none") == 0)
		return NULL;
	return access(path, X_OK) == 0 ? path : NULL;
}

const char *
dt_e2fsck(void)
{
	static const char *path;
	static int known;

	if (!known) {
		known = 1;
		path = e2fsprogs(DT_E2FSCK);
	}
	return path;
}

/* The label tools of the ports (Phase 10, D17); NULL: not installed. */
const char *
dt_e2label(void)
{
	static const char *path;
	static int known;

	if (!known) {
		known = 1;
		path = e2fsprogs(DT_E2LABEL);
	}
	return path;
}

/* tune2fs of e2fsprogs and mlabel of mtools, for uuid (Phase 12). */
const char *
dt_tune2fs(void)
{
	static const char *path;
	static int known;

	if (!known) {
		known = 1;
		path = e2fsprogs(DT_TUNE2FS);
	}
	return path;
}

const char *
dt_mlabel(void)
{
	static const char *path;
	static int known;
	const char *e = getenv("DISKTOOL_MTOOLS");

	if (!known) {
		known = 1;
		path = e != NULL && strcmp(e, "none") == 0 ? NULL :
		    access(DT_MLABEL, X_OK) == 0 ? DT_MLABEL : NULL;
	}
	return path;
}

const char *
dt_fatlabel(void)
{
	static const char *path;
	static int known;
	const char *e = getenv("DISKTOOL_DOSFSTOOLS");

	if (!known) {
		known = 1;
		path = e != NULL && strcmp(e, "none") == 0 ? NULL :
		    access(DT_FATLABEL, X_OK) == 0 ? DT_FATLABEL : NULL;
	}
	return path;
}

const char *
dt_resize2fs(void)
{
	static const char *path;
	static int known;

	if (!known) {
		known = 1;
		path = dt_e2fsck() != NULL ? e2fsprogs(DT_RESIZE2FS) : NULL;
	}
	return path;
}

/*
 * The progress line (Phase 10): while a tool runs, when the output of
 * disktool is a terminal. It shows after PROG_AFTER seconds, and again
 * each second.
 */
#define PROG_AFTER	2
#define PROG_WIDTH	79

struct shown {
	struct dt_prog	 p;
	struct timespec	 t0;
	int		 width;		/* of the line on the terminal; 0: none */
};

static long
prog_secs(const struct shown *sh)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long)(now.tv_sec - sh->t0.tv_sec) -
	    (now.tv_nsec < sh->t0.tv_nsec);
}

static void
prog_clear(struct shown *sh)
{
	if (sh->width > 0)
		printf("\r%*s\r", sh->width, "");
	sh->width = 0;
}

static void
prog_show(struct shown *sh)
{
	char line[256];
	long secs = prog_secs(sh);
	int w;

	if (secs < PROG_AFTER)
		return;
	dt_prog_text(&sh->p, secs, line, sizeof(line));
	line[PROG_WIDTH] = '\0';
	w = (int)strlen(line);
	printf("\r%s", line);
	if (sh->width > w)
		printf("%*s", sh->width - w, "");
	sh->width = sh->width > w ? sh->width : w;
	fflush(stdout);
}

/* A line of the tool: above the progress line. */
static void
prog_line(const char *line, void *arg)
{
	struct shown *sh = arg;

	prog_clear(sh);
	printf("%s\n", line);
	prog_show(sh);
	fflush(stdout);
}

/* Reads the output of the tool from fd until it ends. */
static void
prog_run(int fd, char *const argv[])
{
	struct shown *sh;
	struct pollfd pfd;
	char buf[4096];
	ssize_t n;
	long ms;
	struct timespec now;

	if ((sh = calloc(1, sizeof(*sh))) == NULL) {
		while ((n = read(fd, buf, sizeof(buf))) > 0 ||
		    (n == -1 && errno == EINTR))
			if (n > 0)
				fwrite(buf, 1, n, stdout);
		return;
	}
	dt_prog_init(&sh->p, argv);
	clock_gettime(CLOCK_MONOTONIC, &sh->t0);
	for (;;) {
		clock_gettime(CLOCK_MONOTONIC, &now);
		ms = ((now.tv_nsec - sh->t0.tv_nsec) / 1000000 + 1000) % 1000;
		pfd.fd = fd;
		pfd.events = POLLIN;
		switch (poll(&pfd, 1, (int)(1000 - ms))) {
		case -1:
			if (errno == EINTR)
				continue;
			goto out;
		case 0:
			prog_show(sh);
			continue;
		}
		if ((n = read(fd, buf, sizeof(buf))) == -1 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		dt_prog_feed(&sh->p, buf, (size_t)n, prog_line, sh);
	}
out:
	dt_prog_flush(&sh->p, prog_line, sh);
	prog_clear(sh);
	fflush(stdout);
	free(sh);
}

/*
 * On a terminal, e2fsck and resize2fs tell how far they are when asked:
 * -C 0 and -p go after the name of the tool.
 */
static char *const *
prog_argv(char *const argv[], char **out, int max)
{
	const char *name = base(argv[0]);
	int i, n = 0;

	for (i = 0; argv[i] != NULL; i++)
		;
	if (i + 3 > max)
		return argv;
	out[n++] = argv[0];
	if (strcmp(name, "e2fsck") == 0) {
		out[n++] = "-C";
		out[n++] = "0";
	} else if (strcmp(name, "resize2fs") == 0)
		out[n++] = "-p";
	else
		return argv;
	for (i = 1; argv[i] != NULL; i++)
		out[n++] = argv[i];
	out[n] = NULL;
	return out;
}

/*
 * Runs a base tool and waits for it. When the output of disktool is a
 * terminal, the tool writes to a pipe, and a progress line shows under its
 * output; to a file, the tool writes to that file, as in 1.0.0.
 */
static int
run(char *const argv0[], char *err, size_t esize)
{
	char *more[64];
	char *const *argv = argv0;
	pid_t pid;
	int st, i, fd, pfd[2], tty = isatty(STDOUT_FILENO);

	if (tty && pipe(pfd) == -1)
		tty = 0;
	if (tty)
		argv = prog_argv(argv0, more, (int)(sizeof(more) /
		    sizeof(more[0])));
	printf("   $ %s", base(argv[0]));
	for (i = 1; argv[i] != NULL; i++)
		printf(" %s", argv[i]);
	printf("\n");
	fflush(stdout);
	fflush(stderr);
	switch (pid = fork()) {
	case -1:
		if (tty) {
			close(pfd[0]);
			close(pfd[1]);
		}
		return fail(err, esize, "fork: %s", strerror(errno));
	case 0:
		if ((fd = open("/dev/null", O_RDONLY)) != -1) {
			dup2(fd, STDIN_FILENO);
			if (fd != STDIN_FILENO)
				close(fd);
		}
		if (tty) {
			close(pfd[0]);
			dup2(pfd[1], STDOUT_FILENO);
			/* stderr to a file stays there. */
			if (isatty(STDERR_FILENO))
				dup2(pfd[1], STDERR_FILENO);
			if (pfd[1] > STDERR_FILENO)
				close(pfd[1]);
		}
		execv(argv[0], argv);
		dprintf(STDERR_FILENO, "%s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	if (tty) {
		close(pfd[1]);
		prog_run(pfd[0], argv);
		close(pfd[0]);
	}
	while (waitpid(pid, &st, 0) == -1)
		if (errno != EINTR)
			return fail(err, esize, "waitpid: %s", strerror(errno));
	run_exit = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
	if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
		return 0;
	if (WIFEXITED(st))
		return fail(err, esize, "%s exits %d", base(argv[0]),
		    WEXITSTATUS(st));
	run_signal = WTERMSIG(st);
	return fail(err, esize, "%s stops on signal %d", base(argv[0]),
	    WTERMSIG(st));
}

/*
 * Mount and unmount now (Phase 10): runs a tool from the screen, with its
 * output in out, on one line, for the status line. 0: it exits 0.
 */
static int
run_now(char *const argv[], char *out, size_t size)
{
	char buf[1024], *s;
	size_t len = 0;
	ssize_t got;
	pid_t pid;
	int st, fd, p[2];

	out[0] = '\0';
	if (pipe(p) == -1)
		return fail(out, size, "pipe: %s", strerror(errno));
	switch (pid = fork()) {
	case -1:
		close(p[0]);
		close(p[1]);
		return fail(out, size, "fork: %s", strerror(errno));
	case 0:
		close(p[0]);
		if ((fd = open("/dev/null", O_RDONLY)) != -1)
			dup2(fd, STDIN_FILENO);
		dup2(p[1], STDOUT_FILENO);
		dup2(p[1], STDERR_FILENO);
		execv(argv[0], argv);
		dprintf(STDERR_FILENO, "%s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	close(p[1]);
	while (len < sizeof(buf) - 1 && ((got = read(p[0], buf + len,
	    sizeof(buf) - 1 - len)) > 0 || (got == -1 && errno == EINTR)))
		if (got > 0)
			len += (size_t)got;
	close(p[0]);
	while (waitpid(pid, &st, 0) == -1)
		if (errno != EINTR)
			return fail(out, size, "waitpid: %s", strerror(errno));
	while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == ' '))
		len--;
	buf[len] = '\0';
	for (s = buf; (s = strchr(s, '\n')) != NULL;)
		*s = ';';
	dt_strlcpy(out, buf, size);
	if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
		return 0;
	if (out[0] == '\0')
		snprintf(out, size, "%s exits %d", base(argv[0]),
		    WIFEXITED(st) ? WEXITSTATUS(st) : -1);
	return -1;
}

int
dt_mount_now(const struct dt_disk *d, const struct dt_part *p,
    const char *mp, int ro, char *out, size_t size)
{
	char dev[64], *argv[8];
	int n = 0;

	snprintf(dev, sizeof(dev), "/dev/%s%c", d->name, p->letter);
	argv[n++] = "/sbin/mount";
	if (p->fs.kind == DT_FS_EXT2) {
		argv[n++] = "-t";
		argv[n++] = "ext2fs";
	} else if (p->fs.kind != DT_FS_FFS1 && p->fs.kind != DT_FS_FFS2) {
		argv[n++] = "-t";
		argv[n++] = "msdos";
	}
	if (ro)
		argv[n++] = "-r";
	argv[n++] = dev;
	argv[n++] = (char *)(uintptr_t)mp;
	argv[n] = NULL;
	if (run_now(argv, out, size) == -1)
		return -1;
	snprintf(out, size, "mounted %s on %s%s", dev, mp, ro ?
	    ", read-only" : "");
	return 0;
}

/* Never umount -f: a busy filesystem stays mounted. */
int
dt_umount_now(const struct dt_part *p, char *out, size_t size)
{
	char *argv[] = { "/sbin/umount", NULL, NULL };

	argv[1] = (char *)(uintptr_t)p->mount;
	if (run_now(argv, out, size) == -1)
		return -1;
	snprintf(out, size, "unmounted %s", p->mount);
	return 0;
}

int
dt_swap_now(const struct dt_disk *d, const struct dt_part *p, int on,
    char *out, size_t size)
{
	char dev[64], *argv[] = { "/sbin/swapctl", NULL, NULL, NULL };

	snprintf(dev, sizeof(dev), "/dev/%s%c", d->name, p->letter);
	argv[1] = on ? "-a" : "-d";
	argv[2] = dev;
	if (run_now(argv, out, size) == -1)
		return -1;
	snprintf(out, size, "swap %s: %s", on ? "on" : "off", dev);
	return 0;
}

#ifdef DT_TEST
/* For the progress test: runs argv as Apply runs a tool. */
int
dt_test_run(char *const argv[], char *err, size_t esize)
{
	return run(argv, err, esize);
}
#endif

/*
 * fsck_ext2fs -f: in pass 5 it reads past its block map when the last
 * group ends after the end of the map. Where malloc puts the map decides
 * whether that read stops it with SIGSEGV: now and then on an 8M ext2,
 * each time on most ext2 with 1K blocks from 64M to 511M. The read changes
 * nothing; disktool runs it again, at most FSCK_TRIES times, and then
 * says what the fault is.
 */
#define FSCK_TRIES	5

static int
run_fsck(char *const argv[], char *err, size_t esize)
{
	int i;

	for (i = 1;; i++) {
		run_signal = 0;
		if (run(argv, err, esize) == 0)
			return 0;
		if (strcmp(base(argv[0]), "fsck_ext2fs") != 0 ||
		    run_signal != SIGSEGV)
			return -1;
		if (i == FSCK_TRIES)
			return fail(err, esize, "fsck_ext2fs stops on signal "
			    "%d each time: it reads past its block map (a "
			    "fault of fsck_ext2fs); e2fsck from the e2fsprogs "
			    "package can check this filesystem", SIGSEGV);
		printf("   fsck_ext2fs stopped on signal %d (a fault of "
		    "fsck_ext2fs): again (%d of %d)\n", SIGSEGV, i + 1,
		    FSCK_TRIES);
	}
}

/*
 * The letter of an MBR or GPT entry in the kernel's label: the queue put
 * one in the label (ops.c, give_letter), or the kernel shows one because
 * the disk has no label.
 */
static int
entry_letter(const struct dt_src *s, const struct dt_disk *d,
    const struct dt_outer *o, int *letter, char *err, size_t esize)
{
	struct disklabel l;
	struct partition *p;
	int k;

	if (dt_getlabel(s, &l) == -1)
		return fail(err, esize, "%s: DIOCGDINFO: %s", s->name,
		    strerror(errno));
	for (k = 0; k < l.d_npartitions && k < MAXPARTITIONS; k++) {
		p = &l.d_partitions[k];
		if (k != RAW_PART && DL_GETPSIZE(p) == o->size &&
		    DL_GETPOFFSET(p) == o->start) {
			*letter = 'a' + k;
			return 0;
		}
	}
	return fail(err, esize, "%s: the kernel shows no letter for %s entry "
	    "%d", s->name, d->table == DT_TAB_GPT ? "GPT" : "MBR", o->index);
}

static int
probe(const struct dt_src *s, uint64_t off, uint64_t len, int kind,
    char *err, size_t esize)
{
	struct dt_fs fs;

	memset(&fs, 0, sizeof(fs));
	dt_fs_probe(s, off, len, &fs);
	if (fs.kind != kind)
		return fail(err, esize, "the new filesystem is not there: the "
		    "superblock shows %s, not %s", fs.kind == DT_FS_NONE ?
		    "no filesystem" : dt_fs_name(fs.kind), dt_fs_name(kind));
	if (fs.problem[0] != '\0')
		return fail(err, esize, "the new %s filesystem: %s",
		    dt_fs_name(kind), fs.problem);
	printf("   the superblock shows %s\n", dt_fs_name(kind));
	return 0;
}

/*
 * recover (Phase 13): what find saw at the place must still be there, before
 * the table that holds it is written. after: once written, the same read
 * says what the new entry or letter holds.
 */
static int
recover_check(const struct dt_src *s, const struct dt_op *op, int after,
    char *err, size_t esize)
{
	struct disklabel l;
	struct dt_fs fs;
	uint8_t *b;
	int ok;

	if (op->found == DT_FS_LABEL_FOUND) {
		if ((b = malloc(s->secsize)) == NULL)
			return fail(err, esize, "%s", "out of memory");
		ok = dt_read(s, op->off + DOS_LABELSECTOR, 1, b) == 0 &&
		    dt_label_parse(b, s->secsize, &l) == 0 &&
		    DL_GETBSTART(&l) >= op->off &&
		    DL_GETBEND(&l) <= op->off + op->len;
		free(b);
		if (!ok)
			return fail(err, esize, "the disklabel in sector %llu is "
			    "not there now: nothing is written",
			    (unsigned long long)(op->off + DOS_LABELSECTOR));
		printf("   read: the disklabel in sector %llu is there\n",
		    (unsigned long long)(op->off + DOS_LABELSECTOR));
		return 0;
	}
	memset(&fs, 0, sizeof(fs));
	dt_fs_probe(s, op->off, op->len, &fs);
	if (fs.kind != op->found)
		return fail(err, esize, "the %s at sector %llu is not there now "
		    "(%s): %s", dt_fs_name(op->found),
		    (unsigned long long)op->off, fs.kind == DT_FS_NONE ?
		    "no filesystem" : dt_fs_name(fs.kind), after ? "the backup "
		    "has the table as it was" : "nothing is written");
	if (strcmp(fs.problem, DT_FS_TOOBIG) == 0)
		return fail(err, esize, "the %s at sector %llu is larger than "
		    "%llu sectors: nothing is written", dt_fs_name(op->found),
		    (unsigned long long)op->off, (unsigned long long)op->len);
	if (after && op->letter != 0)
		printf("   read back: %c holds the %s, as it was\n",
		    op->letter, dt_fs_name(op->found));
	else if (after)
		printf("   read back: the entry holds the %s, as it was\n",
		    dt_fs_name(op->found));
	else
		printf("   read: the %s at sector %llu is there\n",
		    dt_fs_name(op->found), (unsigned long long)op->off);
	return 0;
}

/*
 * Clears the first 512K of a partition before a new filesystem, but not
 * sector keep (the disklabel): a newfs leaves the superblocks of other
 * kinds (FFS at 8K, 64K and 256K, ext2 at 1K, FAT at 0), and the old one
 * would still be found first.
 */
static int
clear_start(const struct dt_src *s, uint64_t off, uint64_t len,
    uint64_t keep, char *err, size_t esize)
{
	uint64_t n = 512 * 1024 / s->secsize, a, b;
	uint8_t *buf;
	int rc = 0;

	if (n > len)
		n = len;
	if (n == 0)
		return 0;
	if ((buf = calloc(n, s->secsize)) == NULL)
		return fail(err, esize, "%s", "out of memory");
	a = keep >= off && keep < off + n ? keep - off : n;
	b = a < n ? n - a - 1 : 0;
	if ((a > 0 && dt_write(s, off, a, buf) == -1) ||
	    (b > 0 && dt_write(s, off + a + 1, b, buf) == -1))
		rc = fail(err, esize, "cannot clear sectors %llu to %llu: %s",
		    (unsigned long long)off, (unsigned long long)(off + n - 1),
		    strerror(errno));
	free(buf);
	if (rc == 0)
		printf("   cleared sectors %llu to %llu, for no old superblock"
		    "%s\n", (unsigned long long)off,
		    (unsigned long long)(off + n - 1), a < n ?
		    " (not the disklabel sector)" : "");
	return rc;
}

static int
make_fs(const struct dt_src *s, const char *disk, int letter, uint64_t off,
    uint64_t len, uint64_t keep, int kind, int anyfstype, const char *vlabel,
    char *err, size_t esize)
{
	char dev[64], spc[16], fsz[16], *argv[16];
	int n = 0, c;

	snprintf(dev, sizeof(dev), "/dev/r%s%c", disk, letter);
	switch (kind) {
	case DT_FS_FFS1:
	case DT_FS_FFS2:
		argv[n++] = "/sbin/newfs";
		argv[n++] = "-O";
		argv[n++] = kind == DT_FS_FFS1 ? "1" : "2";
		break;
	case DT_FS_FAT16:
	case DT_FS_FAT32:
		if ((c = dt_fat_spc(kind, len, s->secsize, err, esize)) == -1)
			return -1;
		snprintf(spc, sizeof(spc), "%d", c);
		snprintf(fsz, sizeof(fsz), "%u", dt_fat_size(kind, len,
		    s->secsize, c));
		argv[n++] = "/sbin/newfs_msdos";
		argv[n++] = "-F";
		argv[n++] = kind == DT_FS_FAT16 ? "16" : "32";
		argv[n++] = "-c";
		argv[n++] = spc;
		argv[n++] = "-a";
		argv[n++] = fsz;
		if (vlabel[0] != '\0') {
			argv[n++] = "-L";
			argv[n++] = (char *)(uintptr_t)vlabel;
		}
		break;
	case DT_FS_EXT2:
		argv[n++] = "/sbin/newfs_ext2fs";
		if (anyfstype)
			argv[n++] = "-I";
		if (vlabel[0] != '\0') {
			argv[n++] = "-v";
			argv[n++] = (char *)(uintptr_t)vlabel;
		}
		break;
	default:
		return fail(err, esize, "disktool cannot make the filesystem %s",
		    dt_fs_name(kind));
	}
	argv[n++] = dev;
	argv[n] = NULL;
	if (clear_start(s, off, len, keep, err, esize) == -1 ||
	    run(argv, err, esize) == -1)
		return -1;
	/* An exit code alone is not proof (spike S1). */
	if (probe(s, off, len, kind, err, esize) == -1)
		return -1;
	n = 0;
	if (kind == DT_FS_FAT16 || kind == DT_FS_FAT32) {
		argv[n++] = "/sbin/fsck_msdos";
		argv[n++] = "-n";
	} else if (kind == DT_FS_EXT2) {
		argv[n++] = "/sbin/fsck_ext2fs";
		argv[n++] = "-p";
	} else
		return 0;
	argv[n++] = dev;
	argv[n] = NULL;
	return run_fsck(argv, err, esize);
}

static int
check_fs(const struct dt_src *s, const char *disk, int letter, uint64_t off,
    uint64_t len, int kind, int repair, char *err, size_t esize)
{
	struct dt_fs fs;
	char dev[64], *argv[8];
	int n = 0;

	snprintf(dev, sizeof(dev), "/dev/r%s%c", disk, letter);
	switch (kind) {
	case DT_FS_FFS1:
	case DT_FS_FFS2:
		argv[n++] = "/sbin/fsck_ffs";
		argv[n++] = "-f";
		break;
	case DT_FS_EXT2:
		/*
		 * fsck_ext2fs -n exits 0 on a bad superblock (spike S1), and
		 * e2fsck -y looks for a backup one: neither runs on what is
		 * not ext2. Only the kind counts here: a filesystem that is
		 * not clean, or that has a damaged superblock, is what a check
		 * is for (the plan refuses one that is too big).
		 */
		memset(&fs, 0, sizeof(fs));
		dt_fs_probe(s, off, len, &fs);
		if (fs.kind != kind)
			return fail(err, esize, "the superblock shows %s, not "
			    "%s", fs.kind == DT_FS_NONE ? "no filesystem" :
			    dt_fs_name(fs.kind), dt_fs_name(kind));
		if (dt_e2fsck() == NULL) {
			argv[n++] = "/sbin/fsck_ext2fs";
			argv[n++] = "-f";
			break;
		}
		/*
		 * e2fsck on a raw device finds it one block too small, and -y
		 * stops there: it gets the block device. It exits 1 when it
		 * repaired the filesystem.
		 */
		snprintf(dev, sizeof(dev), "/dev/%s%c", disk, letter);
		argv[n++] = (char *)(uintptr_t)dt_e2fsck();
		argv[n++] = "-f";
		argv[n++] = repair ? "-y" : "-n";
		argv[n++] = dev;
		argv[n] = NULL;
		if (run(argv, err, esize) == 0)
			return 0;
		if (repair && run_exit == 1) {
			printf("   e2fsck repaired the filesystem\n");
			return 0;
		}
		return -1;
	default:
		argv[n++] = "/sbin/fsck_msdos";
		break;
	}
	argv[n++] = repair ? "-y" : "-n";
	argv[n++] = dev;
	argv[n] = NULL;
	return run_fsck(argv, err, esize);
}

/*
 * Relabel (Phase 10): fatlabel or e2label on the block device (spike S1:
 * e2label damaged a superblock on the raw one), then the label read back
 * with disktool's own code, then a check that writes nothing.
 */
static int
relabel_fs(const struct dt_src *s, const char *disk, int letter,
    uint64_t off, uint64_t len, int kind, const char *label, char *err,
    size_t esize)
{
	struct dt_fs fs;
	char dev[64], *argv[8];
	int n = 0;

	snprintf(dev, sizeof(dev), "/dev/%s%c", disk, letter);
	argv[n++] = (char *)(uintptr_t)(kind == DT_FS_EXT2 ? dt_e2label() :
	    dt_fatlabel());
	if (argv[0] == NULL)
		return fail(err, esize, "%s is not installed", kind ==
		    DT_FS_EXT2 ? DT_E2LABEL : DT_FATLABEL);
	argv[n++] = dev;
	argv[n++] = (char *)(uintptr_t)label;
	argv[n] = NULL;
	if (run(argv, err, esize) == -1)
		return -1;
	memset(&fs, 0, sizeof(fs));
	dt_fs_probe(s, off, len, &fs);
	if (fs.kind != kind)
		return fail(err, esize, "the superblock shows %s, not %s",
		    fs.kind == DT_FS_NONE ? "no filesystem" :
		    dt_fs_name(fs.kind), dt_fs_name(kind));
	if (strcmp(fs.label, label) != 0)
		return fail(err, esize, "the label reads \"%s\", not \"%s\"",
		    fs.label, label);
	if (label[0] != '\0')
		printf("   read back: the label is \"%s\"\n", label);
	else
		printf("   read back: no label\n");
	return check_fs(s, disk, letter, off, len, kind, 0, err, esize);
}

/*
 * uuid (Phase 12): tune2fs -U random, or mlabel -n with the label that
 * the filesystem has (U0: with none, mlabel takes the label away), on the
 * block device. Then the UUID read back: a new one, with the same label,
 * and a check that writes nothing.
 */
static int
uuid_fs(const struct dt_src *s, const char *disk, int letter, uint64_t off,
    uint64_t len, int kind, char *err, size_t esize)
{
	struct dt_fs was, fs;
	char dev[64], vol[48], *argv[8];
	int n = 0;

	snprintf(dev, sizeof(dev), "/dev/%s%c", disk, letter);
	memset(&was, 0, sizeof(was));
	dt_fs_probe(s, off, len, &was);
	if (kind == DT_FS_EXT2) {
		if ((argv[n++] = (char *)(uintptr_t)dt_tune2fs()) == NULL)
			return fail(err, esize, "%s is not installed",
			    DT_TUNE2FS);
		argv[n++] = "-U";
		argv[n++] = "random";
	} else {
		if ((argv[n++] = (char *)(uintptr_t)dt_mlabel()) == NULL)
			return fail(err, esize, "%s is not installed",
			    DT_MLABEL);
		/* mtools checks the geometry of a disk; a partition has none. */
		setenv("MTOOLS_SKIP_CHECK", "1", 1);
		snprintf(vol, sizeof(vol), "::%s", was.label);
		argv[n++] = "-i";
		argv[n++] = dev;
		argv[n++] = "-n";
		argv[n++] = vol;
	}
	if (kind == DT_FS_EXT2)
		argv[n++] = dev;
	argv[n] = NULL;
	if (run(argv, err, esize) == -1)
		return -1;
	memset(&fs, 0, sizeof(fs));
	dt_fs_probe(s, off, len, &fs);
	if (fs.kind != kind)
		return fail(err, esize, "the superblock shows %s, not %s",
		    fs.kind == DT_FS_NONE ? "no filesystem" :
		    dt_fs_name(fs.kind), dt_fs_name(kind));
	if (fs.uuid[0] == '\0' || strcmp(fs.uuid, was.uuid) == 0)
		return fail(err, esize, "the %s is still %s", kind ==
		    DT_FS_EXT2 ? "UUID" : "volume ID", fs.uuid[0] != '\0' ?
		    fs.uuid : "none");
	if (strcmp(fs.label, was.label) != 0)
		return fail(err, esize, "the label reads \"%s\", not \"%s\"",
		    fs.label, was.label);
	printf("   read back: the %s is %s, and the label is as it was\n",
	    kind == DT_FS_EXT2 ? "UUID" : "volume ID", fs.uuid);
	return check_fs(s, disk, letter, off, len, kind, 0, err, esize);
}

/* Resize (plan, section 5.4). */

/* The letter of the device that a resize works on, in d. */
static int
resize_letter(const struct dt_src *s, const struct dt_disk *d,
    const struct dt_op *op, int *letter, char *err, size_t esize)
{
	if (op->letter != 0) {
		*letter = op->letter;
		return 0;
	}
	return entry_letter(s, d, &d->outer[op->slot], letter, err, esize);
}

/* e2fsck -f -p or -n on the block device; -p exits 1 after a repair. */
static int
e2fsck_run(const char *disk, int letter, const char *flag, char *err,
    size_t esize)
{
	char dev[64], *argv[6];

	if (dt_e2fsck() == NULL)
		return fail(err, esize, "%s", "e2fsck (e2fsprogs package) is not "
		    "installed");
	snprintf(dev, sizeof(dev), "/dev/%s%c", disk, letter);
	argv[0] = (char *)(uintptr_t)dt_e2fsck();
	argv[1] = "-f";
	argv[2] = (char *)(uintptr_t)flag;
	argv[3] = dev;
	argv[4] = NULL;
	if (run(argv, err, esize) == 0)
		return 0;
	if (strcmp(flag, "-p") == 0 && run_exit == 1) {
		printf("   e2fsck repaired the filesystem\n");
		return 0;
	}
	return -1;
}

/*
 * resize2fs on the block device: on the raw device it finds the partition
 * too small (spike R1). The size is in K; resize2fs rounds it down to
 * whole blocks, so the filesystem never passes the end of the partition.
 */
static int
resize2fs_run(const char *disk, int letter, uint64_t len, uint32_t secsize,
    char *err, size_t esize)
{
	char dev[64], size[32], *argv[5];

	if (dt_resize2fs() == NULL)
		return fail(err, esize, "%s", "resize2fs (e2fsprogs package) is "
		    "not installed");
	snprintf(dev, sizeof(dev), "/dev/%s%c", disk, letter);
	snprintf(size, sizeof(size), "%lluK", (unsigned long long)(len *
	    secsize / 1024));
	argv[0] = (char *)(uintptr_t)dt_resize2fs();
	argv[1] = dev;
	argv[2] = size;
	argv[3] = NULL;
	return run(argv, err, esize);
}

static int
fsck_ffs_p(const char *disk, int letter, int force, char *err, size_t esize)
{
	char dev[64], *argv[5];
	int n = 0;

	snprintf(dev, sizeof(dev), "/dev/r%s%c", disk, letter);
	argv[n++] = "/sbin/fsck_ffs";
	if (force)
		argv[n++] = "-f";
	argv[n++] = "-p";
	argv[n++] = dev;
	argv[n] = NULL;
	return run(argv, err, esize);
}

/*
 * Before the tables, on the disk as it is (now): the check, and resize2fs
 * when ext2 gets smaller. An entry with no letter yet gets its check after
 * the tables (resize_after).
 */
static int
resize_before(const struct dt_src *s, const struct dt_disk *now,
    const struct dt_op *op, char *err, size_t esize)
{
	int letter;

	if (op->kind != DT_OP_RESIZE || op->was_fs == DT_FS_NONE ||
	    op->added != 0)
		return 0;
	if (resize_letter(s, now, op, &letter, err, esize) == -1 ||
	    probe(s, op->off, op->was_len, op->was_fs, err, esize) == -1)
		return -1;
	switch (op->was_fs) {
	case DT_FS_FFS1:
	case DT_FS_FFS2:
		/* growfs refuses a filesystem that is not marked clean. */
		return fsck_ffs_p(now->name, letter, 1, err, esize);
	case DT_FS_EXT2:
		if (e2fsck_run(now->name, letter, "-p", err, esize) == -1)
			return -1;
		if (op->len < op->was_len)
			return resize2fs_run(now->name, letter, op->len,
			    s->secsize, err, esize);
		return 0;
	default:
		return fail(err, esize, "disktool cannot resize %s",
		    dt_fs_name(op->was_fs));
	}
}

/* After the tables, on the disk as it is then (d). */
static int
resize_after(const struct dt_src *s, const struct dt_disk *d,
    const struct dt_op *op, char *err, size_t esize)
{
	char dev[64], *argv[5];
	int letter;

	if (op->was_fs == DT_FS_NONE)
		return 0;
	if (resize_letter(s, d, op, &letter, err, esize) == -1)
		return -1;
	switch (op->was_fs) {
	case DT_FS_FFS1:
	case DT_FS_FFS2:
		snprintf(dev, sizeof(dev), "/dev/r%s%c", d->name, letter);
		argv[0] = "/sbin/growfs";
		argv[1] = "-y";
		argv[2] = dev;
		argv[3] = NULL;
		/* growfs leaves the filesystem marked not clean. */
		if (run(argv, err, esize) == -1 ||
		    fsck_ffs_p(d->name, letter, 0, err, esize) == -1)
			return -1;
		break;
	case DT_FS_EXT2:
		if (op->added != 0 && (probe(s, op->off, op->was_len,
		    op->was_fs, err, esize) == -1 || e2fsck_run(d->name,
		    letter, "-p", err, esize) == -1))
			return -1;
		if (op->len > op->was_len && resize2fs_run(d->name, letter,
		    op->len, s->secsize, err, esize) == -1)
			return -1;
		if (e2fsck_run(d->name, letter, "-n", err, esize) == -1)
			return -1;
		break;
	default:
		return fail(err, esize, "disktool cannot resize %s",
		    dt_fs_name(op->was_fs));
	}
	return probe(s, op->off, op->len, op->was_fs, err, esize);
}

/* /etc/fstab. */

static int
copy_fstab(struct dt_run *r, const char *text, size_t len, char *err,
    size_t esize)
{
	if (r->fstab_saved)
		return 0;
	if (write_file(r->dir, "fstab", text, len, 0644) == -1)
		return fail(err, esize, "%s/fstab: %s", r->dir, strerror(errno));
	r->fstab_saved = 1;
	printf("   saved %s in %s/fstab\n", r->fstab, r->dir);
	return 0;
}

/* Reads r->fstab into *text (NUL at the end); none is an empty one. */
static int
read_fstab(struct dt_run *r, char **text, size_t *len, char *err,
    size_t esize)
{
	size_t cap = 65536;
	ssize_t got = 0;
	int fd;

	*len = 0;
	if ((*text = malloc(cap + 1)) == NULL)
		return fail(err, esize, "%s", "out of memory");
	if ((fd = open(r->fstab, O_RDONLY)) != -1) {
		while ((got = read(fd, *text + *len, cap - *len)) > 0)
			*len += (size_t)got;
		close(fd);
		if (got == -1 || *len == cap)
			return fail(err, esize, "%s cannot be read", r->fstab);
	} else if (errno != ENOENT)
		return fail(err, esize, "%s: %s", r->fstab, strerror(errno));
	(*text)[*len] = '\0';
	return 0;
}

/* Writes the new fstab beside it, and renames it over it. */
static int
write_fstab(struct dt_run *r, const char *out, size_t olen, char *err,
    size_t esize)
{
	char tmp[PATH_MAX];
	int fd;

	snprintf(tmp, sizeof(tmp), "%s.disktool", r->fstab);
	if ((fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644)) == -1 ||
	    write(fd, out, olen) != (ssize_t)olen || fsync(fd) == -1 ||
	    close(fd) == -1 || rename(tmp, r->fstab) == -1)
		return fail(err, esize, "%s: %s", r->fstab, strerror(errno));
	return 0;
}

/*
 * duid (Phase 10): the lines of fstab that name OLD.x name NEW.x, after a
 * copy of the old fstab in the backup folder.
 */
static int
duid_fstab(struct dt_run *r, const char *old, const char *new, char *err,
    size_t esize)
{
	char *text = NULL, *out = NULL;
	size_t len;
	int n, rc = -1;

	if (read_fstab(r, &text, &len, err, esize) == -1)
		goto done;
	if ((out = malloc(len + 1)) == NULL) {
		fail(err, esize, "%s", "out of memory");
		goto done;
	}
	if ((n = dt_fstab_duid(text, old, new, out, len + 1)) == -1) {
		fail(err, esize, "%s is too long", r->fstab);
		goto done;
	}
	if (n == 0) {
		printf("   fstab: no line names %s.x\n", old);
		rc = 0;
		goto done;
	}
	if (copy_fstab(r, text, len, err, esize) == -1 ||
	    write_fstab(r, out, len, err, esize) == -1)
		goto done;
	printf("   fstab: %d line%s name%s %s.x, not %s.x\n", n, n == 1 ? "" :
	    "s", n == 1 ? "s" : "", new, old);
	rc = 0;
done:
	free(text);
	free(out);
	return rc;
}

/* Does the first field of line name partition letter of the disk? */
static int
names_part(const char *line, const char *name, const char *duid, int letter)
{
	char spec[128], want[128];
	size_t n;

	n = strcspn(line, " \t\n");
	if (n == 0 || n >= sizeof(spec) || line[0] == '#')
		return 0;
	memcpy(spec, line, n);
	spec[n] = '\0';
	if (duid[0] != '\0') {
		snprintf(want, sizeof(want), "%s.%c", duid, letter);
		if (strcasecmp(spec, want) == 0)
			return 1;
	}
	snprintf(want, sizeof(want), "/dev/%s%c", name, letter);
	return strcmp(spec, want) == 0;
}

/*
 * The fstab line of a letter: added, changed (mount not empty) or removed
 * (mount empty). The old fstab goes in the backup folder first; the new
 * one is written beside it and renamed over it.
 */
static int
edit_fstab(struct dt_run *r, const struct dt_disk *d, int letter,
    const char *mount, int fstype, char *err, size_t esize)
{
	char *text = NULL, *out = NULL, *line, *next;
	size_t len = 0, olen = 0, cap = 65536;
	int done = 0, rc = -1;
	const char *type = fstype == FS_MSDOS ? "msdos" : fstype ==
	    FS_EXT2FS ? "ext2fs" : "ffs";

	if (read_fstab(r, &text, &len, err, esize) == -1)
		goto done;
	if ((out = malloc(cap + 512)) == NULL) {
		fail(err, esize, "%s", "out of memory");
		goto done;
	}
	if (copy_fstab(r, text, len, err, esize) == -1)
		goto done;
	for (line = text; line != NULL && *line != '\0'; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			*next++ = '\0';
		if (names_part(line, d->name, d->duid, letter)) {
			if (mount[0] != '\0' && !done)
				olen += (size_t)snprintf(out + olen, cap + 512 -
				    olen, "%s.%c %s %s rw 1 2\n", d->duid,
				    letter, mount, type);
			done = 1;
			continue;
		}
		olen += (size_t)snprintf(out + olen, cap + 512 - olen, "%s\n",
		    line);
	}
	if (mount[0] != '\0' && !done)
		olen += (size_t)snprintf(out + olen, cap + 512 - olen,
		    "%s.%c %s %s rw 1 2\n", d->duid, letter, mount, type);
	if (olen >= cap + 512) {
		fail(err, esize, "%s is too long", r->fstab);
		goto done;
	}
	if (write_fstab(r, out, olen, err, esize) == -1)
		goto done;
	if (mount[0] != '\0')
		printf("   fstab: %s.%c %s %s rw 1 2\n", d->duid, letter, mount,
		    type);
	else
		printf("   fstab: removed the line of %s.%c\n", d->duid, letter);
	rc = 0;
done:
	free(text);
	free(out);
	return rc;
}

/*
 * auto, after its label: newfs of each FFS letter, then the fstab of the
 * new system, in a new file when fstab= names one.
 */
static int
auto_after(const struct dt_src *s, const struct dt_disk *d,
    const struct dt_op *op, uint64_t keep, char *err, size_t esize)
{
	const struct dt_part *p;
	char text[2048];
	int i, fd;

	for (i = 0; op->autoletters[i] != '\0'; i++) {
		p = &d->part[op->autoletters[i] - 'a'];
		if ((p->plan & DT_PLAN_FORMAT) && make_fs(s, d->name, p->letter,
		    p->off, p->size, keep, p->planfs, 0, "", err, esize) == -1)
			return -1;
	}
	if (dt_auto_fstab(d, op, d->duid, text, sizeof(text)) == -1)
		return fail(err, esize, "%s", "the fstab is too long");
	printf("   the fstab of the new system:\n");
	for (i = 0; text[i] != '\0'; i++)
		if (i == 0 || text[i - 1] == '\n')
			printf("     %.*s\n", (int)strcspn(text + i, "\n"),
			    text + i);
	if (op->fstabfile[0] == '\0')
		return 0;
	if ((fd = open(op->fstabfile, O_WRONLY | O_CREAT | O_EXCL, 0644)) ==
	    -1 || write(fd, text, strlen(text)) != (ssize_t)strlen(text) ||
	    fsync(fd) == -1 || close(fd) == -1)
		return fail(err, esize, "%s: %s", op->fstabfile,
		    strerror(errno));
	printf("   wrote %s\n", op->fstabfile);
	return 0;
}

/*
 * installboot(8). GPT: it copies the EFI boot programs of this system to
 * the EFI system partition. MBR, or no table: boot goes in the root folder
 * of a, which is mounted for it on a new folder in /tmp; the stage files
 * are named, or installboot would look for them under that folder.
 */
static int	mbr_boot(const struct dt_disk *, int, char *, size_t);

static int
boot_after(const struct dt_disk *d, const struct dt_op *op, char *err,
    size_t esize)
{
	char *ib[] = { INSTALLBOOT, "-v", NULL, NULL };

	(void)op;
	if (d->table == DT_TAB_GPT) {
		ib[2] = (char *)(uintptr_t)d->name;
		return run(ib, err, esize);
	}
	return mbr_boot(d, 0, err, esize);
}

/*
 * installboot of biosboot and /boot, with a mounted in /tmp. own: the
 * /boot of the disk stays (a move of the OpenBSD partition); with no /boot
 * on a, the disk did not boot by MBR, and nothing is written.
 */
static int
mbr_boot(const struct dt_disk *d, int own, char *err, size_t esize)
{
	char dir[PATH_MAX], dev[64], why[256], boot[PATH_MAX + 8];
	char *ib[] = { INSTALLBOOT, "-v", NULL, NULL, NULL, NULL, NULL, NULL };
	char *mnt[] = { "/sbin/mount", "-t", "ffs", dev, dir, NULL };
	char *umnt[] = { "/sbin/umount", dir, NULL };
	struct stat st;
	int rc;

	dt_strlcpy(dir, "/tmp/disktool.XXXXXXXXXX", sizeof(dir));
	if (mkdtemp(dir) == NULL)
		return fail(err, esize, "a folder in /tmp: %s", strerror(errno));
	snprintf(dev, sizeof(dev), "/dev/%sa", d->name);
	if (run(mnt, err, esize) == -1) {
		(void)rmdir(dir);
		return -1;
	}
	ib[2] = "-r";
	ib[3] = dir;
	ib[4] = (char *)(uintptr_t)d->name;
	ib[5] = "/usr/mdec/biosboot";
	ib[6] = "/usr/mdec/boot";
	snprintf(boot, sizeof(boot), "%s/boot", dir);
	if (own && stat(boot, &st) == -1) {
		printf("   no installboot: a has no /boot, so the disk did not "
		    "boot by MBR\n");
		rc = 0;
	} else {
		if (own)
			ib[6] = boot;
		rc = run(ib, err, esize);
	}
	if (run(umnt, why, sizeof(why)) == -1) {
		if (rc == 0)
			fail(err, esize, "%s (a is still mounted on %s)", why,
			    dir);
		return -1;
	}
	if (rmdir(dir) == -1 && rc == 0)
		return fail(err, esize, "%s: %s", dir, strerror(errno));
	return rc;
}

static int	read_now(const struct dt_run *, const struct dt_src *,
		    struct dt_disk *, char *, size_t);

/* A check of each letter of the OpenBSD area that holds a filesystem. */
static int
area_checks(const struct dt_src *s, const struct dt_disk *d, char *err,
    size_t esize)
{
	const struct dt_part *p;
	int k;

	for (k = 0; k < d->npart; k++) {
		p = &d->part[k];
		if (dt_own_letter(p) && dt_checked_fs(p->fs.kind) &&
		    check_fs(s, d->name, p->letter, p->off, p->size, p->fs.kind,
		    0, err, esize) == -1)
			return -1;
	}
	return 0;
}

static int	sr_after(const struct dt_run *, const struct dt_src *,
		    const struct dt_disk *, const struct dt_op *, char *,
		    size_t);

/* The steps of op after the tables: filesystems and fstab. */
static int
tool_steps(struct dt_run *r, const struct dt_src *s, const struct dt_disk *d,
    const struct dt_op *op, char *err, size_t esize)
{
	const struct dt_part *p = NULL;
	const struct dt_outer *o = NULL;
	uint64_t keep;
	int letter, kind;

	/* A move of the OpenBSD entry: each letter (installboot ran). */
	if (op->kind == DT_OP_MOVE && op->area)
		return area_checks(s, d, err, esize);
	/* A move and a copy: the check at the new place. */
	if (op->kind == DT_OP_MOVE || op->kind == DT_OP_COPY) {
		if (!dt_checked_fs(op->was_fs))
			return 0;
		if (op->kind == DT_OP_MOVE)
			letter = op->letter;
		else
			letter = op->to_letter;
		if (letter == 0 && entry_letter(s, d, &d->outer[op->slot],
		    &letter, err, esize) == -1)
			return -1;
		return check_fs(s, d->name, letter, op->off, op->len,
		    op->was_fs, 0, err, esize);
	}
	if (op->letter != 0)
		p = &d->part[op->slot];
	else if (op->kind != DT_OP_INIT && op->kind != DT_OP_DELETE)
		o = &d->outer[op->slot];

	keep = d->haslabel ? d->labelsect : UINT64_MAX;
	switch (op->kind) {
	case DT_OP_CREATE:
	case DT_OP_FORMAT:
		if (p != NULL && (p->plan & DT_PLAN_FORMAT)) {
			if (make_fs(s, d->name, p->letter, p->off, p->size,
			    keep, p->planfs, 0, p->fs.label, err, esize) == -1)
				return -1;
		} else if (o != NULL && (o->plan & DT_PLAN_FORMAT)) {
			kind = o->planfs;
			if (entry_letter(s, d, o, &letter, err, esize) == -1 ||
			    make_fs(s, d->name, letter, o->start, o->size, keep,
			    kind, dt_ext2_any_fstype(d, op->slot),
			    d->outerfs[op->slot].label, err, esize) == -1)
				return -1;
		}
		if (p != NULL && op->kind == DT_OP_CREATE &&
		    p->mount[0] != '\0')
			return edit_fstab(r, d, p->letter, p->mount, p->fstype,
			    err, esize);
		return 0;
	case DT_OP_CHECK:
		if (p != NULL)
			return check_fs(s, d->name, p->letter, p->off, p->size,
			    op->was_fs, op->repair, err, esize);
		if (entry_letter(s, d, o, &letter, err, esize) == -1)
			return -1;
		return check_fs(s, d->name, letter, o->start, o->size,
		    op->was_fs, op->repair, err, esize);
	case DT_OP_MOUNT:
		return edit_fstab(r, d, p->letter, p->mount, p->fstype, err,
		    esize);
	case DT_OP_DUID:
		if (d->image || op->nofstab)
			return 0;
		return duid_fstab(r, op->was, d->duid, err, esize);
	case DT_OP_RELABEL:
		if (p != NULL)
			letter = p->letter;
		else if (entry_letter(s, d, o, &letter, err, esize) == -1)
			return -1;
		return relabel_fs(s, d->name, letter, op->off, op->len,
		    op->was_fs, op->vlabel, err, esize);
	case DT_OP_UUID:
		if (p != NULL)
			letter = p->letter;
		else if (entry_letter(s, d, o, &letter, err, esize) == -1)
			return -1;
		return uuid_fs(s, d->name, letter, op->off, op->len,
		    op->was_fs, err, esize);
	case DT_OP_RESIZE:
		return resize_after(s, d, op, err, esize);
	case DT_OP_AUTO:
		return auto_after(s, d, op, keep, err, esize);
	case DT_OP_INSTALLBOOT:
		return boot_after(d, op, err, esize);
	case DT_OP_SOFTRAID:
	case DT_OP_ATTACH:
	case DT_OP_DETACH:
		return sr_after(r, s, d, op, err, esize);
	default:
		return 0;
	}
}

/* softraid (Phase 8). */

/* The device of chunk c of a queue on disk d: "sd2a". */
static void
sr_name(const struct dt_disk *d, const struct dt_chunkref *c, char *buf,
    size_t size)
{
	snprintf(buf, size, "%s%c", c->disk[0] != '\0' ? c->disk : d->name,
	    c->letter);
}

/*
 * The chunks of op on other disks, read again: still as the queue found
 * them, and not in use (rule 2). The chunks on d were checked by
 * dt_op_apply on the disk as it is now.
 */
static int
sr_recheck(const struct dt_run *r, const struct dt_disk *d,
    const struct dt_op *op, char *err, size_t esize)
{
	const struct dt_chunkref *c;
	struct dt_chunkref now;
	struct dt_disk *od;
	struct dt_src src;
	char name[300], why[256];
	int i, rc = 0;

	if ((od = malloc(sizeof(*od))) == NULL)
		return fail(err, esize, "%s", "out of memory");
	for (i = 1; i < op->nchunk && rc == 0; i++) {
		c = &op->chunk[i];
		if (c->disk[0] == '\0')
			continue;
		sr_name(d, c, name, sizeof(name));
		if (dt_open_disk(c->disk, &src, why, sizeof(why)) == -1) {
			rc = fail(err, esize, "%s", why);
			break;
		}
		now = *c;
		if (read_now(r, &src, od, why, sizeof(why)) == -1 ||
		    dt_chunk_fill(od, &now, why, sizeof(why)) == -1)
			rc = fail(err, esize, "%s: %s", c->disk, why);
		else if (now.off != c->off || now.len != c->len ||
		    now.fstype != c->fstype || now.srvalid != c->srvalid ||
		    strcmp(now.sruuid, c->sruuid) != 0)
			rc = fail(err, esize, "%s is not as the queue expects",
			    name);
		else if (now.use != 0)
			rc = fail(err, esize, "%s is in use now", name);
		dt_close(&src);
	}
	free(od);
	return rc;
}

/*
 * Clears sectors 16 to 79 (of 512 bytes) of chunk c, its softraid
 * metadata: with it, bioctl -c attaches the old volume, or stops (S8b,
 * S8d). s is the disk of the queue, open for writing.
 */
static int
sr_clear(const struct dt_src *s, const struct dt_disk *d,
    const struct dt_chunkref *c, char *err, size_t esize)
{
	struct dt_disk *od;
	struct dt_src w;
	const struct dt_src *to = s;
	uint8_t *zero;
	uint64_t first, count;
	char name[300], why[256];
	int rc = 0;

	sr_name(d, c, name, sizeof(name));
	if (c->disk[0] != '\0') {
		if (dt_open_disk(c->disk, &w, why, sizeof(why)) == -1)
			return fail(err, esize, "%s", why);
		if ((od = calloc(1, sizeof(*od))) == NULL) {
			dt_close(&w);
			return fail(err, esize, "%s", "out of memory");
		}
		dt_strlcpy(od->name, c->disk, sizeof(od->name));
		od->secsize = w.secsize;
		od->nsect = w.nsect;
		dt_close(&w);
		rc = dt_open_rw(od, &w, why, sizeof(why));
		free(od);
		if (rc == -1)
			return fail(err, esize, "%s", why);
		to = &w;
	}
	first = c->off + 16 * 512 / to->secsize;
	count = (64 * 512 + to->secsize - 1) / to->secsize;
	if ((zero = calloc(count, to->secsize)) == NULL)
		rc = fail(err, esize, "%s", "out of memory");
	else if (dt_write(to, first, count, zero) == -1 ||
	    fsync(to->fd) == -1)
		rc = fail(err, esize, "%s: cannot clear sectors %llu to %llu",
		    name, (unsigned long long)first,
		    (unsigned long long)(first + count - 1));
	else
		printf("   cleared the old softraid metadata of %s\n", name);
	free(zero);
	if (to != s)
		dt_close(&w);
	return rc;
}

static const char *
sr_level_arg(int level)
{
	switch (level) {
	case 0:
		return "0";
	case 1:
		return "1";
	case 5:
		return "5";
	case 'C':
		return "C";
	case 'c':
		return "c";
	case 0x1c:
		return "1C";
	}
	return "?";
}

/* softraid, attach and detach: bioctl, and what it made. */
static int
sr_after(const struct dt_run *r, const struct dt_src *s,
    const struct dt_disk *d, const struct dt_op *op, char *err,
    size_t esize)
{
	const struct dt_biovol *v;
	struct dt_bio b;
	char list[DT_SR_MAXCHUNK * 320], name[300], *argv[16];
	size_t len;
	int i, n = 0, k;

	if (op->kind == DT_OP_DETACH) {
		argv[n++] = "/sbin/bioctl";
		argv[n++] = "-d";
		argv[n++] = (char *)(uintptr_t)op->vdev;
		argv[n] = NULL;
		if (run(argv, err, esize) == -1)
			return -1;
		dt_bio_query(&b);
		if (b.ok && dt_bio_volume(&b, op->vdev) != NULL)
			return fail(err, esize, "%s is still attached",
			    op->vdev);
		printf("   detached %s\n", op->vdev);
		return 0;
	}
	if (sr_recheck(r, d, op, err, esize) == -1)
		return -1;
	list[0] = '\0';
	for (i = 0; i < op->nchunk; i++) {
		if (op->kind == DT_OP_SOFTRAID && op->chunk[i].srvalid &&
		    sr_clear(s, d, &op->chunk[i], err, esize) == -1)
			return -1;
		sr_name(d, &op->chunk[i], name, sizeof(name));
		len = strlen(list);
		snprintf(list + len, sizeof(list) - len, "%s/dev/%s",
		    i > 0 ? "," : "", name);
	}
	argv[n++] = "/sbin/bioctl";
	if (op->kind == DT_OP_SOFTRAID) {
		argv[n++] = "-C";
		argv[n++] = "force";
	}
	argv[n++] = "-c";
	argv[n++] = (char *)(uintptr_t)sr_level_arg(op->level);
	if (op->passfile[0] != '\0') {
		argv[n++] = "-p";
		argv[n++] = (char *)(uintptr_t)op->passfile;
	}
	argv[n++] = "-l";
	argv[n++] = list;
	argv[n++] = "softraid0";
	argv[n] = NULL;
	if (run(argv, err, esize) == -1)
		return -1;
	dt_bio_query(&b);
	if (!b.ok)
		return fail(err, esize, "%s", "the softraid volumes cannot be "
		    "read");
	if ((v = dt_bio_chunk(&b, d->name, op->letter, &k)) == NULL)
		return fail(err, esize, "bioctl shows no volume with %s%c",
		    d->name, op->letter);
	printf("   the volume: %s, a disk of %llu sectors (%s, %s)\n", v->dev,
	    (unsigned long long)(v->size / 512), dt_sr_level(
	    (uint32_t)v->level), dt_bio_vstatus(v->status));
	return 0;
}

/* Reads the disk of s, with what is in use now. */
static int
read_now(const struct dt_run *r, const struct dt_src *s, struct dt_disk *d,
    char *err, size_t esize)
{
	struct dt_uses us;

	if (dt_disk_read(s, d) == -1)
		return fail(err, esize, "%s: cannot read sector 0", s->name);
	if (!d->image) {
		if (r->uses != NULL)
			dt_uses_apply(r->uses, d);
		else {
			if (dt_uses_load(&us) == -1) {
				dt_uses_free(&us);
				return fail(err, esize, "%s", "the mounted "
				    "filesystems and the swap in use cannot be "
				    "read");
			}
			dt_uses_apply(&us, d);
			dt_uses_free(&us);
		}
	}
	dt_disk_check(d);
	return 0;
}

/* Move and copy (plan, 5.3). */

/* Is op a move of swap, in the tables only? */
static int
swap_move(const struct dt_op *op)
{
	return op->kind == DT_OP_MOVE && op->letter != 0 &&
	    op->was_fstype == FS_SWAP && op->was_fs == DT_FS_NONE;
}

/* The device letter of what moves, in d. */
static int
move_letter(const struct dt_src *s, const struct dt_disk *d, int letter,
    int entry, int *out, char *err, size_t esize)
{
	int i;

	if (letter != 0) {
		*out = letter;
		return 0;
	}
	for (i = 0; i < d->nouter; i++)
		if (d->outer[i].index == entry)
			return entry_letter(s, d, &d->outer[i], out, err, esize);
	return fail(err, esize, "there is no entry %d", entry);
}

/* Makes the folder of the journal, as for a backup folder. */
static int
journal_folder(const char *path, char *err, size_t esize)
{
	char dir[PATH_MAX], *slash;

	dt_strlcpy(dir, path, sizeof(dir));
	if ((slash = strrchr(dir, '/')) == NULL || slash == dir)
		return 0;
	*slash = '\0';
	if (mkdir(dir, 0700) == -1 && errno != EEXIST)
		return fail(err, esize, "%s: %s", dir, strerror(errno));
	return 0;
}

/*
 * A move, before its tables: the check at the old place, then the data
 * with the journal, which then says "tables".
 */
static int
move_data(const struct dt_run *r, const struct dt_src *s,
    const struct dt_disk *now, const struct dt_op *op, struct dt_journal *j,
    char *err, size_t esize)
{
	uint64_t shift;
	int letter;

	if (swap_move(op)) {
		printf("   swap: there is no data to move\n");
		return 0;
	}
	if (dt_checked_fs(op->was_fs) && (move_letter(s, now, op->letter,
	    op->entry, &letter, err, esize) == -1 || check_fs(s, now->name,
	    letter, op->was_off, op->len, op->was_fs, 0, err, esize) == -1))
		return -1;
	if (op->area && area_checks(s, now, err, esize) == -1)
		return -1;
	memset(j, 0, sizeof(*j));
	j->fd = -1;
	dt_strlcpy(j->path, r->journal, sizeof(j->path));
	dt_strlcpy(j->disk, now->image ? r->target : now->name,
	    sizeof(j->disk));
	j->image = now->image;
	j->secsize = now->secsize;
	j->nsect = now->nsect;
	if (now->haslabel && !now->newlabel)
		dt_strlcpy(j->duid, now->duid, sizeof(j->duid));
	dt_strlcpy(j->op, op->text, sizeof(j->op));
	j->letter = op->letter;
	j->entry = op->entry;
	j->table = now->table;
	j->fs = op->was_fs;
	j->src = op->was_off;
	j->dst = op->off;
	j->len = op->len;
	j->chunk = dt_move_chunk(now->secsize);
	shift = j->dst > j->src ? j->dst - j->src : j->src - j->dst;
	j->buffered = shift < j->chunk && shift < j->len;
	j->keep = op->keepebr != 0 ? op->keepebr : now->haslabel ?
	    now->labelsect : UINT64_MAX;
	j->ebr = op->keepebr != 0;
	j->area = op->area ? now->bstart : UINT64_MAX;
	j->boot = op->bootagain;
	/* A flush first: a disk that cannot be flushed stops it here. */
	if (dt_sync(s, err, esize) == -1 ||
	    journal_folder(j->path, err, esize) == -1 ||
	    dt_journal_start(j, err, esize) == -1)
		return -1;
	printf("   journal: %s\n", j->path);
	if (dt_move_copy(s, j, err, esize) == -1) {
		dt_strlcpy(err + strlen(err), "; the move stopped: disktool "
		    "resume finishes it or puts it back", esize - strlen(err));
		return -1;
	}
	printf("   moved the data: %llu pieces%s\n", (unsigned long long)
	    dt_journal_chunks(j), j->buffered ? ", each one through the "
	    "journal" : "");
	if (dt_journal_state(j, DT_J_TABLES, dt_journal_chunks(j), 0, err,
	    esize) == -1)
		return -1;
#ifdef DT_TEST
	dt_stop_here('t');
#endif
	return 0;
}

/*
 * The source of a copy from another disk, read again now: it must be
 * where the queue found it, with the same filesystem, and not in use.
 */
static int
copy_open(const struct dt_run *r, const struct dt_disk *d,
    const struct dt_op *op, struct dt_src *from, char *err, size_t esize)
{
	struct dt_disk *od;
	struct dt_op tmp;
	char why[256];
	int rc = -1;

	if ((d->image ? dt_open_image(op->from, d->secsize, from, why,
	    sizeof(why)) : dt_open_disk(op->from, from, why,
	    sizeof(why))) == -1)
		return fail(err, esize, "%s", why);
	if ((od = malloc(sizeof(*od))) == NULL) {
		dt_close(from);
		return fail(err, esize, "%s", "out of memory");
	}
	tmp = *op;
	if (read_now(r, from, od, why, sizeof(why)) == -1 ||
	    dt_copy_source(od, &tmp, why, sizeof(why)) == -1)
		fail(err, esize, "%s: %s", op->from, why);
	else if (tmp.src.off != op->src.off || tmp.src.len != op->src.len ||
	    tmp.src.fs.kind != op->src.fs.kind)
		fail(err, esize, "%s: %s is not as the queue expects", op->from,
		    op->src.name);
	else
		rc = 0;
	free(od);
	if (rc == -1)
		dt_close(from);
	return rc;
}

/* A copy, before its tables: the check of the source, then the data. */
static int
copy_data(const struct dt_run *r, const struct dt_src *s,
    const struct dt_disk *now, const struct dt_op *op, char *err,
    size_t esize)
{
	const struct dt_srcpart *sp = &op->src;
	const struct dt_src *src = s;
	struct dt_src other;
	struct dt_disk *od = NULL;
	int letter, rc = -1;

	other.fd = -1;
	if (op->from[0] != '\0') {
		if (copy_open(r, now, op, &other, err, esize) == -1)
			return -1;
		src = &other;
	}
	if (dt_checked_fs(sp->fs.kind)) {
		letter = sp->dev;
		if (letter == 0) {
			if ((od = malloc(sizeof(*od))) == NULL) {
				fail(err, esize, "%s", "out of memory");
				goto done;
			}
			if (read_now(r, src, od, err, esize) == -1 ||
			    move_letter(src, od, 0, sp->entry, &letter, err,
			    esize) == -1)
				goto done;
		}
		if (check_fs(src, op->from[0] != '\0' ? op->from : now->name,
		    letter, sp->off, sp->len, sp->fs.kind, 0, err, esize) == -1)
			goto done;
	}
	if (dt_sync(s, err, esize) == -1)
		goto done;
	if (dt_copy_blocks(src, sp->off, sp->label, s, op->off,
	    now->haslabel ? now->labelsect : UINT64_MAX, op->len, err,
	    esize) == -1)
		goto done;
	printf("   copied the data: sectors %llu to %llu to sectors %llu to "
	    "%llu\n", (unsigned long long)sp->off,
	    (unsigned long long)(sp->off + sp->len - 1),
	    (unsigned long long)op->off,
	    (unsigned long long)(op->off + op->len - 1));
	rc = 0;
done:
	free(od);
	if (src == &other)
		dt_close(&other);
	return rc;
}

/*
 * Partitions that the queue made with no filesystem (by their letter, or
 * their MBR or GPT index): they have none until the queue ends, as in the
 * preview, even when old data at their start looks like a filesystem when
 * Apply reads the disk again. A move of one copies its blocks, with no
 * check; a resize changes the tables only.
 */
struct nofs {
	char	letter[DT_MAXPART];
	char	entry[256];
};

static void
nofs_clear(const struct nofs *nf, struct dt_disk *d)
{
	struct dt_part *p;
	int i, k;

	for (i = 0; i < d->npart; i++) {
		p = &d->part[i];
		if (p->letter != 0 && nf->letter[i])
			memset(&p->fs, 0, sizeof(p->fs));
	}
	for (k = 0; k < d->nouter; k++) {
		if (d->outer[k].index < 0 || d->outer[k].index > 255 ||
		    !nf->entry[d->outer[k].index])
			continue;
		memset(&d->outerfs[k], 0, sizeof(d->outerfs[k]));
		for (i = 0; i < d->npart; i++)
			if (d->part[i].letter != 0 &&
			    d->part[i].origin == DT_FROM_OUTER &&
			    d->part[i].outer == k)
				memset(&d->part[i].fs, 0,
				    sizeof(d->part[i].fs));
	}
}

/* After op, which next shows: what has no filesystem now. */
static void
nofs_note(struct nofs *nf, const struct dt_disk *next, const struct dt_op *op)
{
	int letter = 0, entry = -1, on = 0;

	switch (op->kind) {
	case DT_OP_CREATE:
		letter = op->letter;
		entry = op->entry;
		on = !((letter != 0 ? next->part[op->slot].plan :
		    next->outer[op->slot].plan) & DT_PLAN_FORMAT);
		break;
	case DT_OP_DELETE:
	case DT_OP_FORMAT:
		letter = op->letter;
		entry = op->entry;
		break;
	case DT_OP_COPY:
		letter = op->to_letter;
		entry = op->to_entry;
		break;
	default:
		return;
	}
	if (letter != 0)
		nf->letter[letter - 'a'] = (char)on;
	else if (entry >= 0 && entry < 256)
		nf->entry[entry] = (char)on;
}

/*
 * Runs the queue on the disk of base, which is the disk as the queue was
 * made for it. At the end base is the disk as read again. Returns the
 * number of operations done, or -1 when one failed.
 */
int
dt_apply(struct dt_run *r, struct dt_disk *base, const struct dt_queue *q)
{
	struct dt_disk *want = NULL, *now = NULL, *next = NULL;
	struct dt_journal j;
	struct dt_src s;
	struct dt_op op;
	struct nofs nf;
	char err[512], why[256];
	int i, wo, wl, done = 0, failed = 1, moved;

	j.fd = -1;
	memset(&nf, 0, sizeof(nf));
	if (access(r->journal, F_OK) == 0) {
		printf("disktool: %s exists: a move was stopped; disktool resume "
		    "finishes it or puts it back, before any other change\n",
		    r->journal);
		return -1;
	}
	if (dt_open_rw(base, &s, err, sizeof(err)) == -1) {
		printf("disktool: %s\n", err);
		return -1;
	}
	if ((want = malloc(sizeof(*want))) == NULL ||
	    (now = malloc(sizeof(*now))) == NULL ||
	    (next = malloc(sizeof(*next))) == NULL) {
		snprintf(err, sizeof(err), "%s", "out of memory");
		goto out;
	}
	*want = *base;
	dt_disk_check(want);
	for (i = 0; i < q->n; i++) {
		op = q->op[i];
		printf("\n%d. %s\n", i + 1, op.text);
		fflush(stdout);

		/* 1. The disk must be as the queue expects. */
		if (read_now(r, &s, now, err, sizeof(err)) == -1)
			goto out;
		if (!dt_tables_equal(want, now, why, sizeof(why))) {
			snprintf(err, sizeof(err), "the disk is not as the queue "
			    "expects (%s): stop", why);
			goto out;
		}
		nofs_clear(&nf, now);
		*next = *now;
		if (dt_op_apply(next, &op, why, sizeof(why)) == -1) {
			snprintf(err, sizeof(err), "%s: stop", why);
			goto out;
		}
		dt_new_ids(next);
		wo = !dt_outer_equal(next, now, why, sizeof(why));
		wl = next->haslabel && !dt_label_equal(next, now, why,
		    sizeof(why));

		/* 2. The backup, before the first write. */
		if ((wo || wl || needs_tools(next, &op)) &&
		    backup_queue(r, &s, now, q, err, sizeof(err)) == -1)
			goto out;

		/* What must run while the tables are as they are. */
		moved = 0;
		if (resize_before(&s, now, &op, err, sizeof(err)) == -1 ||
		    (op.kind == DT_OP_COPY && copy_data(r, &s, now, &op, err,
		    sizeof(err)) == -1) || (op.kind == DT_OP_MOVE &&
		    move_data(r, &s, now, &op, &j, err, sizeof(err)) == -1)) {
			dt_strlcpy(why, err, sizeof(why));
			snprintf(err, sizeof(err), "%s: stop", why);
			goto out;
		}
		if (op.kind == DT_OP_MOVE && !swap_move(&op))
			moved = 1;
		if (op.kind == DT_OP_RECOVER && recover_check(&s, &op, 0, err,
		    sizeof(err)) == -1)
			goto out;

		/* 3. The tables, and 4. read them back. */
		if (wo && op.kind == DT_OP_CREATE && now->obsd < 0 &&
		    next->obsd >= 0 && next->table != DT_TAB_NONE &&
		    clear_old_label(&s, next, err, sizeof(err)) == -1)
			goto out;
		if (wo && (write_outer(&s, now, next, op.kind == DT_OP_INIT &&
		    r->hasmbrcode ? r->mbrcode : NULL, err, sizeof(err)) == -1 ||
		    dt_reload(&s, err, sizeof(err)) == -1))
			goto out;
#ifdef DT_TEST
		/* A move of the OpenBSD entry: the entry is new, the label not. */
		if (moved && op.area)
			dt_stop_here('o');
#endif
		if (wl && write_label(&s, now, next, err, sizeof(err)) == -1)
			goto out;
		if ((wo || wl) && op.kind == DT_OP_RECOVER &&
		    op.found == DT_FS_LABEL_FOUND) {
			/* The disklabel of the entry: as it is on the disk. */
			if (read_now(r, &s, now, err, sizeof(err)) == -1)
				goto out;
			if (!dt_outer_equal(next, now, why, sizeof(why))) {
				snprintf(err, sizeof(err), "read back: %s: stop",
				    why);
				goto out;
			}
			if (!now->haslabel || now->labelsect != op.off +
			    DOS_LABELSECTOR) {
				snprintf(err, sizeof(err), "read back: the kernel "
				    "shows no disklabel in sector %llu: stop",
				    (unsigned long long)(op.off +
				    DOS_LABELSECTOR));
				goto out;
			}
			printf("   read back: the %s is as written, and the "
			    "disklabel in sector %llu is there\n",
			    now->table == DT_TAB_GPT ? "GPT" : "MBR",
			    (unsigned long long)now->labelsect);
			*next = *now;
		} else if (wo || wl) {
			if (read_now(r, &s, now, err, sizeof(err)) == -1)
				goto out;
			if (!dt_tables_equal(next, now, why, sizeof(why))) {
				snprintf(err, sizeof(err), "read back: %s: stop",
				    why);
				goto out;
			}
			printf("   read back: the tables are as written\n");
			if (op.kind == DT_OP_RECOVER && recover_check(&s, &op, 1,
			    err, sizeof(err)) == -1)
				goto out;
		}

		/* The move is done when the tables show the new place. */
		/*
		 * installboot while the journal is there: after a stop,
		 * resume finish runs it again.
		 */
		if (moved && (op.area || op.keepebr != 0) && (dt_move_saved(&s,
		    &j, err,
		    sizeof(err)) == -1 || (op.bootagain && mbr_boot(next, 1,
		    err, sizeof(err)) == -1)))
			goto out;
		if (moved) {
#ifdef DT_TEST
			dt_stop_here('r');
#endif
			if (dt_journal_remove(&j, err, sizeof(err)) == -1)
				goto out;
			printf("   journal: removed\n");
		}

		/* 5. Filesystems and fstab. */
		if (tool_steps(r, &s, next, &op, err, sizeof(err)) == -1) {
			dt_strlcpy(why, err, sizeof(why));
			snprintf(err, sizeof(err), "%s: stop", why);
			goto out;
		}
		*want = *next;
		nofs_note(&nf, next, &op);
		done++;
	}
	failed = 0;
out:
	if (failed)
		printf("disktool: %s\n", err);
	if (done < q->n && done > 0)
		printf("disktool: %d of %d operations are done; the disk is "
		    "as they left it\n", done, q->n);
	if (now != NULL && read_now(r, &s, now, err, sizeof(err)) == 0)
		*base = *now;
	if (j.fd != -1)
		close(j.fd);
	dt_close(&s);
	free(want);
	free(now);
	free(next);
	return failed ? -1 : done;
}

/* Resume: a move that was stopped (plan, 5.3). */

/*
 * Where are the tables of d for the move of j: 1 at the old place, 2 at
 * the new place, 0 neither. *in_use: what moves is in use.
 */
static int
resume_place(const struct dt_disk *d, const struct dt_journal *j,
    int *in_use)
{
	const struct dt_part *p;
	uint64_t off = 0, size = 0;
	int i, k;

	*in_use = 0;
	if (j->letter != 0) {
		k = j->letter - 'a';
		if (!d->haslabel || k >= d->npart || d->part[k].letter == 0)
			return 0;
		p = &d->part[k];
		off = p->off;
		size = p->size;
		*in_use = p->use != 0;
	} else {
		if (d->table != j->table)
			return 0;
		for (i = 0; i < d->nouter; i++)
			if (d->outer[i].index == j->entry)
				break;
		if (i == d->nouter)
			return 0;
		off = d->outer[i].start;
		size = d->outer[i].size;
		for (k = 0; k < d->npart; k++)
			if (d->part[k].letter != 0 && d->part[k].origin ==
			    DT_FROM_OUTER && d->part[k].outer == i &&
			    d->part[k].use != 0)
				*in_use = 1;
		/*
		 * The OpenBSD entry: nothing of the disk in use. 3: the entry
		 * shows the new place, and the disklabel the old one.
		 */
		if (j->area != UINT64_MAX) {
			for (k = 0; k < d->npart; k++)
				if (d->part[k].letter != 0 && d->part[k].use != 0)
					*in_use = 1;
			if (off == j->src)
				return 1;
			if (off != j->dst || !d->haslabel)
				return 0;
			if (d->bstart == j->area)
				return 3;
			return d->bstart == j->area - j->src + j->dst ? 2 : 0;
		}
	}
	if (size != j->len)
		return 0;
	return off == j->src ? 1 : off == j->dst ? 2 : 0;
}

/* The backup before resume writes the tables, as Apply makes one. */
static int
resume_backup(struct dt_run *r, const struct dt_src *s,
    const struct dt_disk *now, const struct dt_disk *next, char *err,
    size_t esize)
{
	struct dt_backup b;
	struct disklabel l;

	memset(&b, 0, sizeof(b));
	dt_strlcpy(b.disk, now->image ? r->target : now->name, sizeof(b.disk));
	b.image = now->image;
	b.secsize = now->secsize;
	b.nsect = now->nsect;
	if (now->haslabel)
		dt_strlcpy(b.duid, now->duid, sizeof(b.duid));
	if (ranges_of(now, &b) == -1 || ranges_of(next, &b) == -1)
		return fail(err, esize, "the backup has room for %d pieces "
		    "of the disk, and the tables need more", DT_MAXRANGE);
	return save_backup(r, s, &b, label_now(s, now, &l), "before resume",
	    err, esize);
}

/*
 * disktool resume: finishes the move of the journal (back 0), or puts its
 * copied chunks back (back 1). d is the disk, as read. Only the move is
 * done: the rest of its queue is not. Returns 0 or -1.
 */
int
dt_resume(struct dt_run *r, struct dt_disk *d, int back)
{
	struct dt_disk *now = NULL, *next = NULL;
	struct dt_journal j;
	struct dt_src s;
	char err[512] = "", why[256];
	int place, busy, wo, wl, letter, rc = -1;
	uint64_t at;

	s.fd = -1;
	if (dt_journal_read(r->journal, &j, 1, err, sizeof(err)) != 1) {
		if (j.fd == -1 && err[0] == '\0')
			snprintf(err, sizeof(err), "%s", "no move was stopped");
		printf("disktool: %s\n", err[0] != '\0' ? err :
		    "no move was stopped");
		return -1;
	}
	err[0] = '\0';
	if ((now = malloc(sizeof(*now))) == NULL ||
	    (next = malloc(sizeof(*next))) == NULL) {
		snprintf(err, sizeof(err), "%s", "out of memory");
		goto out;
	}
	if (j.nsect != d->nsect || j.secsize != d->secsize) {
		snprintf(err, sizeof(err), "%s has %llu sectors of %u bytes, and "
		    "the journal is of a disk with %llu sectors of %u bytes",
		    d->name, (unsigned long long)d->nsect, d->secsize,
		    (unsigned long long)j.nsect, j.secsize);
		goto out;
	}
	if (j.duid[0] != '\0' && strcmp(j.duid, d->duid) != 0) {
		snprintf(err, sizeof(err), "the journal is of the disk with duid "
		    "%s, and %s has %s", j.duid, d->name, d->haslabel ?
		    d->duid : "no disklabel");
		goto out;
	}
	if (dt_open_rw(d, &s, err, sizeof(err)) == -1)
		goto out;
	if (read_now(r, &s, now, err, sizeof(err)) == -1)
		goto out;
	place = resume_place(now, &j, &busy);
	if (busy) {
		snprintf(err, sizeof(err), "%s", "what moves is in use: unmount "
		    "it first");
		goto out;
	}
	if (place == 0) {
		snprintf(err, sizeof(err), "the tables of %s show what moves "
		    "neither at sector %llu (the old place) nor at sector %llu "
		    "(the new place), with %llu sectors: disktool stops",
		    d->name, (unsigned long long)j.src,
		    (unsigned long long)j.dst, (unsigned long long)j.len);
		goto out;
	}
	if (place == 3 && (back || j.state != DT_J_TABLES)) {
		snprintf(err, sizeof(err), "%s", back ? "the table shows the "
		    "new place, and the disklabel the old one: the move can "
		    "only be finished" : "the table shows the new place, but "
		    "the journal says that not all pieces are there: disktool "
		    "stops");
		goto out;
	}
	if (place == 2 && (back || j.state != DT_J_TABLES)) {
		snprintf(err, sizeof(err), "%s", back ? "the tables show the new "
		    "place: the move is done; finish only removes the journal" :
		    "the tables show the new place, but the journal says that "
		    "not all pieces are there: disktool stops");
		goto out;
	}

	if (back) {
		printf("\nPut back the pieces of \"%s\"\n", j.op);
		if (dt_move_back(&s, &j, err, sizeof(err)) == -1)
			goto out;
		printf("   put back: %llu pieces; the tables did not change\n",
		    (unsigned long long)j.total);
		at = j.src;
	} else {
		printf("\nFinish \"%s\"\n", j.op);
		if (place == 1 || place == 3) {
			if (dt_move_copy(&s, &j, err, sizeof(err)) == -1)
				goto out;
			if (j.state != DT_J_TABLES && dt_journal_state(&j,
			    DT_J_TABLES, dt_journal_chunks(&j), 0, err,
			    sizeof(err)) == -1)
				goto out;
			printf("   moved the data: all %llu pieces are at the "
			    "new place\n", (unsigned long long)
			    dt_journal_chunks(&j));
			*next = *now;
			if (place == 3)
				dt_move_area(next, j.src, j.dst);
			else if (dt_move_tables(next, j.letter, j.entry, j.dst,
			    why, sizeof(why)) == -1) {
				snprintf(err, sizeof(err), "%s", why);
				goto out;
			}
			dt_disk_check(next);
			wo = !dt_outer_equal(next, now, why, sizeof(why));
			wl = next->haslabel && !dt_label_equal(next, now, why,
			    sizeof(why));
			if (resume_backup(r, &s, now, next, err,
			    sizeof(err)) == -1)
				goto out;
			if (wo && (write_outer(&s, now, next, NULL, err,
			    sizeof(err)) == -1 || dt_reload(&s, err,
			    sizeof(err)) == -1))
				goto out;
			if (wl && write_label(&s, now, next, err,
			    sizeof(err)) == -1)
				goto out;
			if (read_now(r, &s, now, err, sizeof(err)) == -1)
				goto out;
			if (!dt_tables_equal(next, now, why, sizeof(why))) {
				snprintf(err, sizeof(err), "read back: %s: stop",
				    why);
				goto out;
			}
			printf("   read back: the tables are as written\n");
		} else
			printf("   the tables show the new place already\n");
		if (dt_move_saved(&s, &j, err, sizeof(err)) == -1)
			goto out;
		if (j.area != UINT64_MAX && j.boot && !now->image &&
		    mbr_boot(now, 1, err, sizeof(err)) == -1)
			goto out;
		at = j.dst;
	}
	if (dt_journal_remove(&j, err, sizeof(err)) == -1)
		goto out;
	printf("   journal: removed\n");
	if (j.area != UINT64_MAX) {
		if (read_now(r, &s, now, err, sizeof(err)) == -1 ||
		    area_checks(&s, now, err, sizeof(err)) == -1)
			goto out;
	} else if (dt_checked_fs(j.fs)) {
		if (read_now(r, &s, now, err, sizeof(err)) == -1 ||
		    move_letter(&s, now, j.letter, j.entry, &letter, err,
		    sizeof(err)) == -1 || check_fs(&s, now->name, letter, at,
		    j.len, j.fs, 0, err, sizeof(err)) == -1)
			goto out;
	}
	printf("   done; the rest of the queue of that Apply did not run\n");
	rc = 0;
out:
	if (rc == -1)
		printf("disktool: %s\n", err);
	if (j.fd != -1)
		close(j.fd);
	if (s.fd != -1) {
		if (now != NULL && read_now(r, &s, now, err, sizeof(err)) == 0)
			*d = *now;
		dt_close(&s);
	}
	free(now);
	free(next);
	return rc;
}

/* Restore. */

static int
safe_file(const char *f)
{
	return f[0] != '\0' && f[0] != '.' && strlen(f) < 40 &&
	    strspn(f, "abcdefghijklmnopqrstuvwxyz0123456789.-") == strlen(f);
}

/* Reads the list ("sectors") of the backup in dir. */
int
dt_backup_read(const char *dir, struct dt_backup *b, char *err, size_t esize)
{
	char path[PATH_MAX], line[512], file[64];
	unsigned long long first, count, step, times, v;
	FILE *f;
	int lineno = 0, rc = 0, k;

	memset(b, 0, sizeof(*b));
	snprintf(path, sizeof(path), "%s/sectors", dir);
	if ((f = fopen(path, "r")) == NULL)
		return fail(err, esize, "%s: %s", path, strerror(errno));
	while (rc == 0 && fgets(line, sizeof(line), f) != NULL) {
		lineno++;
		line[strcspn(line, "\n")] = '\0';
		if (line[0] == '#' || line[0] == '\0')
			continue;
		if (strncmp(line, "disk ", 5) == 0)
			dt_strlcpy(b->disk, line + 5, sizeof(b->disk));
		else if (sscanf(line, "image %llu", &v) == 1)
			b->image = v != 0;
		else if (sscanf(line, "secsize %llu", &v) == 1 && v >= 512 &&
		    v <= 65536)
			b->secsize = (uint32_t)v;
		else if (sscanf(line, "sectors %llu", &v) == 1)
			b->nsect = v;
		else if (strncmp(line, "duid ", 5) == 0)
			dt_strlcpy(b->duid, strcmp(line + 5, "-") == 0 ? "" :
			    line + 5, sizeof(b->duid));
		else if ((k = sscanf(line, "range %63s %llu %llu %llu %llu",
		    file, &first, &count, &step, &times)) >= 3 && k != 4 &&
		    safe_file(file) && count > 0 && count <= 1024 &&
		    b->nrange < DT_MAXRANGE && (k == 3 || (times >= 2 &&
		    times <= DT_MAXTIMES && step >= count))) {
			dt_strlcpy(b->r[b->nrange].file, file,
			    sizeof(b->r[0].file));
			b->r[b->nrange].first = first;
			b->r[b->nrange].count = count;
			b->r[b->nrange].step = k == 3 ? 0 : step;
			b->r[b->nrange].times = k == 3 ? 1 : times;
			b->nrange++;
		} else
			rc = fail(err, esize, "%s:%d: not understood", path,
			    lineno);
	}
	fclose(f);
	if (rc == 0 && (b->disk[0] == '\0' || b->secsize == 0 ||
	    b->nsect == 0 || b->nrange == 0))
		rc = fail(err, esize, "%s: not a disktool backup", path);
	return rc;
}

/*
 * Puts the sectors of backup b (in dir) back on the disk of d, which must
 * have the size of the backup. The sectors as they are now go in a new
 * backup first, so a restore can be undone too.
 */
int
dt_restore(struct dt_run *r, const struct dt_backup *b, const char *dir,
    struct dt_disk *d)
{
	struct dt_backup now;
	struct dt_src s;
	struct disklabel l;
	char path[PATH_MAX], err[512];
	uint8_t *buf, *chk;
	uint64_t piece, t, at;
	ssize_t len;
	int i, fd, rc = -1;

	if (d->nsect != b->nsect || d->secsize != b->secsize) {
		printf("disktool: %s has %llu sectors of %u bytes; the backup "
		    "is of %llu sectors of %u bytes\n", d->name,
		    (unsigned long long)d->nsect, d->secsize,
		    (unsigned long long)b->nsect, b->secsize);
		return -1;
	}
	if (dt_open_rw(d, &s, err, sizeof(err)) == -1) {
		printf("disktool: %s\n", err);
		return -1;
	}
	now = *b;
	dt_strlcpy(now.disk, d->image ? r->target : d->name, sizeof(now.disk));
	dt_strlcpy(now.duid, d->haslabel ? d->duid : "", sizeof(now.duid));
	if (save_backup(r, &s, &now, label_now(&s, d, &l), "before restore",
	    err, sizeof(err)) == -1) {
		printf("disktool: %s\n", err);
		dt_close(&s);
		return -1;
	}
	for (i = b->nrange - 1; i >= 0; i--) {
		piece = b->r[i].count * b->secsize;
		len = (ssize_t)(piece * b->r[i].times);
		if ((buf = malloc((size_t)len)) == NULL ||
		    (chk = malloc((size_t)piece)) == NULL) {
			free(buf);
			snprintf(err, sizeof(err), "%s", "out of memory");
			goto out;
		}
		snprintf(path, sizeof(path), "%s/%s", dir, b->r[i].file);
		if ((fd = open(path, O_RDONLY)) == -1 ||
		    read(fd, buf, (size_t)len) != len) {
			snprintf(err, sizeof(err), "%s: %s", path, fd == -1 ?
			    strerror(errno) : "too short");
			if (fd != -1)
				close(fd);
			free(buf);
			free(chk);
			goto out;
		}
		close(fd);
		for (t = 0; t < b->r[i].times; t++) {
			at = piece_at(&b->r[i], t);
			if (dt_write(&s, at, b->r[i].count, buf + t * piece) ==
			    -1 || fsync(s.fd) == -1 ||
			    dt_read(&s, at, b->r[i].count, chk) == -1) {
				snprintf(err, sizeof(err), "%s: sectors %llu to "
				    "%llu cannot be written", d->name,
				    (unsigned long long)at, (unsigned long long)
				    (at + b->r[i].count - 1));
				break;
			}
			if (memcmp(buf + t * piece, chk, (size_t)piece) != 0) {
				snprintf(err, sizeof(err), "read back: sectors "
				    "%llu to %llu are not as in %s: stop",
				    (unsigned long long)at, (unsigned long long)
				    (at + b->r[i].count - 1), b->r[i].file);
				break;
			}
		}
		free(buf);
		free(chk);
		if (t < b->r[i].times)
			goto out;
		if (b->r[i].times > 1)
			printf("   wrote %s back to %llu pieces of %llu sectors, "
			    "from sector %llu, every %llu sectors\n",
			    b->r[i].file, (unsigned long long)b->r[i].times,
			    (unsigned long long)b->r[i].count,
			    (unsigned long long)b->r[i].first,
			    (unsigned long long)b->r[i].step);
		else
			printf("   wrote %s back to sectors %llu to %llu\n",
			    b->r[i].file, (unsigned long long)b->r[i].first,
			    (unsigned long long)(b->r[i].first +
			    b->r[i].count - 1));
	}
	if (dt_reload(&s, err, sizeof(err)) == -1)
		goto out;
	printf("   read back: the tables are as written\n");
	rc = 0;
out:
	if (rc == -1)
		printf("disktool: %s\n", err);
	if (dt_disk_read(&s, d) == 0)
		dt_disk_check(d);
	dt_close(&s);
	return rc;
}
