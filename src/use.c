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
 * use.c: what the running system uses: mounted filesystems (getfsstat),
 * active swap (swapctl), attached softraid chunks (softraid.c) and the
 * mount points in /etc/fstab. Loaded before
 * the disks are read, and applied to each disk that is not an image.
 * Apply loads them again before each operation; it stops when they cannot
 * be loaded, since a step on a disk in use must not run blind.
 */
#include <sys/types.h>
#include <sys/mount.h>
#include <sys/swap.h>

#include <fstab.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "disktool.h"

enum { USE_MOUNT, USE_SWAP, USE_FSTAB, USE_FSTABSWAP };

struct dt_use {
	char		 disk[24];
	int		 letter;
	int		 kind;
	char		 path[96];
	uint64_t	 size;
	uint64_t	 free;
};

static struct dt_use *
add_use(struct dt_uses *us, const char *dev, int kind)
{
	struct dt_use *u, *nu;
	char disk[24];
	int letter;

	if (dt_devname(dev, disk, sizeof(disk), &letter) == -1)
		return NULL;
	if ((nu = reallocarray(us->u, us->n + 1, sizeof(*nu))) == NULL)
		return NULL;
	us->u = nu;
	u = &us->u[us->n++];
	memset(u, 0, sizeof(*u));
	dt_strlcpy(u->disk, disk, sizeof(u->disk));
	u->letter = letter;
	u->kind = kind;
	return u;
}

int
dt_uses_load(struct dt_uses *us)
{
	struct statfs *sf = NULL;
	struct swapent *se = NULL;
	struct fstab *fe;
	struct dt_use *u;
	int n, i, rc = 0;

	us->n = 0;
	us->u = NULL;
	dt_bio_query(&us->bio);

	n = getfsstat(NULL, 0, MNT_NOWAIT);
	if (n == -1)
		rc = -1;
	if (n > 0 && (sf = calloc(n, sizeof(*sf))) != NULL &&
	    (n = getfsstat(sf, (size_t)n * sizeof(*sf), MNT_NOWAIT)) > 0)
		for (i = 0; i < n; i++) {
			u = add_use(us, sf[i].f_mntfromname, USE_MOUNT);
			if (u == NULL)
				continue;
			dt_strlcpy(u->path, sf[i].f_mntonname, sizeof(u->path));
			u->size = sf[i].f_blocks * (uint64_t)sf[i].f_bsize;
			u->free = sf[i].f_bfree * (uint64_t)sf[i].f_bsize;
		}
	free(sf);

	n = swapctl(SWAP_NSWAP, NULL, 0);
	if (n == -1)
		rc = -1;
	if (n > 0 && (se = calloc(n, sizeof(*se))) != NULL &&
	    (n = swapctl(SWAP_STATS, se, n)) > 0)
		for (i = 0; i < n; i++)
			if (se[i].se_flags & SWF_ENABLE)
				add_use(us, se[i].se_path, USE_SWAP);
	free(se);

	if (setfsent()) {
		while ((fe = getfsent()) != NULL) {
			if (strcmp(fe->fs_type, FSTAB_SW) == 0)
				add_use(us, fe->fs_spec, USE_FSTABSWAP);
			else if (strcmp(fe->fs_type, FSTAB_XX) != 0 &&
			    (u = add_use(us, fe->fs_spec, USE_FSTAB)) != NULL)
				dt_strlcpy(u->path, fe->fs_file,
				    sizeof(u->path));
		}
		endfsent();
	}
	return rc;
}

void
dt_uses_apply(const struct dt_uses *us, struct dt_disk *d)
{
	const struct dt_use *u;
	struct dt_part *p;
	int i, k;

	dt_bio_apply(&us->bio, d);
	if (d->image)
		return;
	/* A chunk whose volume has a mounted filesystem or swap (S8c). */
	for (k = 0; k < d->npart; k++) {
		p = &d->part[k];
		p->srbusy[0] = '\0';
		for (i = 0; p->srdev[0] != '\0' && i < us->n; i++) {
			u = &us->u[i];
			if (strcmp(u->disk, p->srdev) != 0)
				continue;
			if (u->kind == USE_MOUNT)
				snprintf(p->srbusy, sizeof(p->srbusy), "%s%c is "
				    "mounted on %s", u->disk, u->letter, u->path);
			else if (u->kind == USE_SWAP)
				snprintf(p->srbusy, sizeof(p->srbusy), "%s%c is "
				    "swap", u->disk, u->letter);
			else
				continue;
			break;
		}
	}
	for (i = 0; i < us->n; i++) {
		u = &us->u[i];
		if (strcmp(u->disk, d->name) != 0 &&
		    (d->duid[0] == '\0' || strcasecmp(u->disk, d->duid) != 0))
			continue;
		k = u->letter - 'a';
		if (k < 0 || k >= d->npart || d->part[k].letter == 0)
			continue;
		p = &d->part[k];
		switch (u->kind) {
		case USE_MOUNT:
			p->use |= DT_USE_MOUNTED;
			p->mounted = 1;
			dt_strlcpy(p->mount, u->path, sizeof(p->mount));
			p->fs.have_space = 1;
			p->fs.size = u->size;
			p->fs.free = u->free;
			if (strcmp(p->fs.problem, "not clean") == 0)
				p->fs.problem[0] = '\0';
			break;
		case USE_SWAP:
			p->use |= DT_USE_SWAP;
			if (!p->mounted)
				dt_strlcpy(p->mount, "swap", sizeof(p->mount));
			break;
		case USE_FSTABSWAP:
			if (!p->mounted && p->mount[0] == '\0')
				dt_strlcpy(p->mount, "swap", sizeof(p->mount));
			break;
		case USE_FSTAB:
			if (!p->mounted && p->mount[0] == '\0')
				dt_strlcpy(p->mount, u->path, sizeof(p->mount));
			break;
		}
	}
}

void
dt_uses_free(struct dt_uses *us)
{
	free(us->u);
	us->u = NULL;
	us->n = 0;
}
