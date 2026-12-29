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
 * softraid.c: softraid(4). The metadata in sector 16 of each chunk, read
 * by disktool itself (spike S8b), and the volumes that are attached now,
 * from the bio ioctls (spike S8a). pledge(2) kills a process that sends
 * BIOCLOCATE, so a child started before the pledge sends the ioctls, on a
 * byte from a socket, and sends back what it found.
 */
#include <sys/types.h>
#include <sys/disklabel.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <dev/biovar.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "disktool.h"

/* The metadata (softraidvar.h, version 6): packed, little-endian. */
#define SR_META_SECTOR	16
#define SR_MAGIC_LO	0x6372616dU	/* 0x4d4152436372616d: "marcCRAM" */
#define SR_MAGIC_HI	0x4d415243U
#define SR_HEAD		168		/* struct sr_metadata */
#define SR_CHUNK	92		/* struct sr_meta_chunk */

static void
copy_name(char *dst, size_t size, const uint8_t *src, size_t len)
{
	size_t i;

	for (i = 0; i < len && i + 1 < size && src[i] != '\0'; i++)
		dst[i] = (src[i] >= 0x20 && src[i] < 0x7f) ? (char)src[i] :
		    '?';
	dst[i] = '\0';
}

/* The name of a device without "/dev/": "/dev/sd1a" is "sd1a". */
static void
short_dev(char *dst, size_t size, const uint8_t *src, size_t len)
{
	char buf[64];

	copy_name(buf, sizeof(buf), src, len);
	dt_strlcpy(dst, strncmp(buf, "/dev/", 5) == 0 ? buf + 5 : buf, size);
}

/*
 * Reads the softraid metadata of the partition of len sectors at off.
 * m->valid is 0 when there is none (no magic); m->problem says what is
 * wrong with metadata that has the magic.
 */
void
dt_sr_probe(const struct dt_src *s, uint64_t off, uint64_t len,
    struct dt_srmeta *m)
{
	uint8_t *buf, *c;
	size_t bytes = 2048;
	uint32_t i, n;

	memset(m, 0, sizeof(*m));
	if (len < SR_META_SECTOR + 64 || s->secsize == 0)
		return;
	bytes = (bytes + s->secsize - 1) / s->secsize * s->secsize;
	if ((buf = malloc(bytes)) == NULL)
		return;
	if (dt_read(s, off + SR_META_SECTOR, bytes / s->secsize, buf) == -1 ||
	    dt_le32(buf) != SR_MAGIC_LO || dt_le32(buf + 4) != SR_MAGIC_HI) {
		free(buf);
		return;
	}
	m->valid = 1;
	m->version = dt_le32(buf + 8);
	for (i = 0; i < 16; i++)
		snprintf(m->uuid + 2 * i, sizeof(m->uuid) - 2 * i, "%02x",
		    buf[16 + i]);
	m->nchunk = dt_le32(buf + 32);
	m->chunkid = dt_le32(buf + 36);
	m->level = dt_le32(buf + 52);
	m->vsize = dt_le64(buf + 56);
	short_dev(m->vdev, sizeof(m->vdev), buf + 112, 32);
	m->datablk = dt_le32(buf + 148);
	if (m->version != 6)
		snprintf(m->problem, sizeof(m->problem), "softraid metadata "
		    "version %u, not 6", m->version);
	else if (m->nchunk == 0 || m->chunkid >= m->nchunk)
		snprintf(m->problem, sizeof(m->problem), "%s", "the softraid "
		    "metadata is damaged");
	n = m->nchunk < DT_SR_MAXCHUNK ? m->nchunk : DT_SR_MAXCHUNK;
	for (i = 0; i < n && SR_HEAD + (i + 1) * SR_CHUNK <= bytes; i++) {
		c = buf + SR_HEAD + i * SR_CHUNK;
		short_dev(m->chunk[i], sizeof(m->chunk[i]), c + 8, 32);
		m->cstatus[i] = dt_le32(c + 88);
		m->nent++;
	}
	free(buf);
}

/* The level of a volume, as bioctl(8) shows it. */
const char *
dt_sr_level(uint32_t level)
{
	static char buf[16];

	switch (level) {
	case 0:
		return "RAID 0";
	case 1:
		return "RAID 1";
	case 5:
		return "RAID 5";
	case 'C':
		return "CRYPTO";
	case 'c':
		return "CONCAT";
	case 0x1c:
		return "RAID 1C";
	}
	snprintf(buf, sizeof(buf), "level %u", level);
	return buf;
}

const char *
dt_bio_vstatus(int status)
{
	switch (status) {
	case BIOC_SVONLINE:
		return "online";
	case BIOC_SVOFFLINE:
		return "offline";
	case BIOC_SVDEGRADED:
		return "degraded";
	case BIOC_SVBUILDING:
		return "building";
	case BIOC_SVSCRUB:
		return "scrubbing";
	case BIOC_SVREBUILD:
		return "rebuilding";
	}
	return "invalid";
}

const char *
dt_bio_cstatus(int status)
{
	switch (status) {
	case BIOC_SDONLINE:
		return "online";
	case BIOC_SDOFFLINE:
		return "offline";
	case BIOC_SDFAILED:
		return "failed";
	case BIOC_SDREBUILD:
		return "rebuilding";
	case BIOC_SDHOTSPARE:
		return "hot spare";
	case BIOC_SDUNUSED:
		return "unused";
	case BIOC_SDSCRUB:
		return "scrubbing";
	}
	return "invalid";
}

/* The volumes of softraid0, from the bio ioctls on fd (/dev/bio). */
static void
bio_read(int fd, struct dt_bio *b)
{
	struct bio_locate bl;
	struct bioc_inq bi;
	struct bioc_vol bv;
	struct bioc_disk bd;
	struct dt_biovol *v;
	int i, k;

	memset(b, 0, sizeof(*b));
	memset(&bl, 0, sizeof(bl));
	bl.bl_name = "softraid0";
	if (fd == -1 || ioctl(fd, BIOCLOCATE, &bl) == -1) {
		/* No softraid in this kernel: no volumes, and that is known. */
		b->ok = fd != -1 && errno == ENOENT;
		return;
	}
	memset(&bi, 0, sizeof(bi));
	bi.bi_bio.bio_cookie = bl.bl_bio.bio_cookie;
	if (ioctl(fd, BIOCINQ, &bi) == -1)
		return;
	for (i = 0; i < bi.bi_novol && b->nvol < DT_BIO_MAXVOL; i++) {
		memset(&bv, 0, sizeof(bv));
		bv.bv_bio.bio_cookie = bl.bl_bio.bio_cookie;
		bv.bv_volid = i;
		if (ioctl(fd, BIOCVOL, &bv) == -1)
			return;
		v = &b->vol[b->nvol++];
		dt_strlcpy(v->dev, bv.bv_dev, sizeof(v->dev));
		v->level = bv.bv_level;
		v->status = bv.bv_status;
		v->size = bv.bv_size;
		for (k = 0; k < bv.bv_nodisk && k < DT_SR_MAXCHUNK; k++) {
			memset(&bd, 0, sizeof(bd));
			bd.bd_bio.bio_cookie = bl.bl_bio.bio_cookie;
			bd.bd_volid = i;
			bd.bd_diskid = k;
			if (ioctl(fd, BIOCDISK, &bd) == -1)
				return;
			copy_name(v->chunk[k], sizeof(v->chunk[k]),
			    (const uint8_t *)bd.bd_vendor,
			    sizeof(bd.bd_vendor));
			v->cstatus[k] = bd.bd_status;
			v->nchunk++;
		}
	}
	b->ok = 1;
}

static int bio_sock = -1;

/*
 * Starts the child that sends the bio ioctls. Call it before pledge(2),
 * once. With no /dev/bio (not root), there is no child, and each query
 * says that the volumes are not known.
 */
void
dt_bio_start(void)
{
	struct dt_bio b;
	unsigned char c;
	ssize_t k;
	int sv[2], fd;

	if (bio_sock != -1 || (fd = open("/dev/bio", O_RDWR)) == -1)
		return;
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1) {
		close(fd);
		return;
	}
	switch (fork()) {
	case -1:
		close(sv[0]);
		close(sv[1]);
		close(fd);
		return;
	case 0:
		close(sv[0]);
		signal(SIGINT, SIG_IGN);
		signal(SIGQUIT, SIG_IGN);
		signal(SIGTSTP, SIG_IGN);
		signal(SIGHUP, SIG_IGN);
		if (unveil("/", "") == -1 || unveil(NULL, NULL) == -1)
			_exit(1);
		for (;;) {
			if ((k = read(sv[1], &c, 1)) == -1 && errno == EINTR)
				continue;
			if (k != 1)
				_exit(0);
			bio_read(fd, &b);
			if (write(sv[1], &b, sizeof(b)) != (ssize_t)sizeof(b))
				_exit(0);
		}
	}
	close(sv[1]);
	close(fd);
	if (fcntl(sv[0], F_SETFD, FD_CLOEXEC) == -1) {
		close(sv[0]);
		return;
	}
	bio_sock = sv[0];
}

/* The volumes that are attached now. b->ok is 0 when they are not known. */
void
dt_bio_query(struct dt_bio *b)
{
	unsigned char c = 1;
	size_t got = 0;
	ssize_t k;

	memset(b, 0, sizeof(*b));
#ifdef DT_TEST
	if (getenv("DISKTOOL_BIO") != NULL &&
	    strcmp(getenv("DISKTOOL_BIO"), "none") == 0)
		return;
#endif
	/*
	 * Never the ioctls here: after pledge(2), they kill disktool. With
	 * no child (not root), the volumes are not known.
	 */
	if (bio_sock == -1 || write(bio_sock, &c, 1) != 1)
		return;
	while (got < sizeof(*b)) {
		k = read(bio_sock, (char *)b + got, sizeof(*b) - got);
		if (k == -1 && errno == EINTR)
			continue;
		if (k <= 0) {
			memset(b, 0, sizeof(*b));
			return;
		}
		got += (size_t)k;
	}
}

/* The volume of b that is disk name, or NULL. */
const struct dt_biovol *
dt_bio_volume(const struct dt_bio *b, const char *name)
{
	int i;

	for (i = 0; b->ok && i < b->nvol; i++)
		if (strcmp(b->vol[i].dev, name) == 0)
			return &b->vol[i];
	return NULL;
}

/*
 * The volume of b that has partition letter of disk as a chunk, or NULL;
 * *k is the index of the chunk.
 */
const struct dt_biovol *
dt_bio_chunk(const struct dt_bio *b, const char *disk, int letter, int *k)
{
	char dname[24];
	int i, j, l;

	for (i = 0; b->ok && i < b->nvol; i++)
		for (j = 0; j < b->vol[i].nchunk; j++)
			if (dt_devname(b->vol[i].chunk[j], dname,
			    sizeof(dname), &l) == 0 && l == letter &&
			    strcmp(dname, disk) == 0) {
				*k = j;
				return &b->vol[i];
			}
	return NULL;
}

/*
 * What b says about disk d: a volume, and its chunks that are attached
 * (in use). When b is not known, each partition with fstype RAID on a
 * disk is in use, since disktool cannot tell.
 */
void
dt_bio_apply(const struct dt_bio *b, struct dt_disk *d)
{
	const struct dt_biovol *v;
	struct dt_part *p;
	int i, k;

	d->isvol = 0;
	if (d->image)
		return;
	if ((v = dt_bio_volume(b, d->name)) != NULL) {
		d->isvol = 1;
		d->vol = *v;
	}
	for (i = 0; i < d->npart; i++) {
		p = &d->part[i];
		p->srdev[0] = '\0';
		p->srstatus = 0;
		if (p->letter == 0 || p->letter == 'c')
			continue;
		if (!b->ok) {
			if (p->fstype == FS_RAID)
				p->use |= DT_USE_RAID;
			continue;
		}
		if ((v = dt_bio_chunk(b, d->name, p->letter, &k)) != NULL) {
			p->use |= DT_USE_RAID;
			dt_strlcpy(p->srdev, v->dev, sizeof(p->srdev));
			p->srstatus = v->cstatus[k];
		}
	}
}
