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
 * mkimg: makes a disk image for the tests from a spec, with no root and no
 * disk. One command on each line; '#' starts a comment.
 *
 *   size SECTORS [SECSIZE]          the image (sparse); first line
 *   mbr N TYPE START SIZE [active]  MBR entry N (0-3), TYPE in hex
 *   mbrempty                        an MBR with no entries
 *   logical TYPE START SIZE [EBR]   a logical partition in the extended
 *                                   one; its EBR is at EBR, or at START - 1
 *                                   (the first EBR is at the start of the
 *                                   extended); an extended one with no
 *                                   logical lines gets an empty EBR
 *   gpt                             a GPT with 128 entries and a
 *                                   protective MBR (mbr lines then make a
 *                                   hybrid MBR)
 *   gptpart N TYPE START SIZE [NAME]  TYPE: openbsd, efi, linux, msdata or
 *                                   a GUID
 *   gptbackup LBA                   the backup header at LBA, not at the
 *                                   last sector (a disk that has grown)
 *   label DUID BSTART BEND          a disklabel; BEND "end" is the disk end
 *   labelat SECTOR                  the label in SECTOR, not in the usual
 *                                   place
 *   part L OFFSET SIZE FSTYPE       label partition L; FSTYPE as disklabel
 *                                   names it, or a number
 *   softraid SECTOR LEVEL ID N VSIZE VDEV CHUNK...
 *                                   softraid metadata in sector 16 of the
 *                                   chunk at SECTOR: LEVEL 1 or C, chunk ID
 *                                   of N, a volume of VSIZE sectors, last
 *                                   attached as VDEV, the chunk devices
 *   put SECTOR FILE                 copy FILE into the image at SECTOR
 *   poke BYTE HEX...                change bytes, after all the rest
 */
#include <sys/types.h>
#include <sys/disklabel.h>

#include <ctype.h>
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "disktool.h"

#define MAXLOG		32
#define MAXPOKE		32
#define GPT_NENT	128
#define GPT_ENTSIZE	128

struct mbrent {
	int		 used;
	uint8_t		 type;
	uint32_t	 start, size;
	int		 active;
	uint32_t	 ebr;		/* logical: its EBR, 0 for START - 1 */
};

struct gptent {
	int		 used;
	char		 type[40];
	uint64_t	 start, size;
	char		 name[40];
};

static uint64_t	 nsect;
static uint32_t	 secsize = 512;
static struct mbrent mbr[4], logical[MAXLOG];
static int	 nlogical, gpt, mbrempty;
static struct gptent gptent[GPT_NENT];
static uint64_t	 gptalt;
static int	 haslabel;
static struct disklabel lab;
static uint64_t	 labelat;
static int	 fd;

struct put {
	uint64_t	 sector;
	char		*file;
};
static struct put puts_[32];
static int	 nputs;

struct srmeta {
	uint64_t	 sector;
	uint32_t	 level, id, n;
	uint64_t	 vsize;
	char		 vdev[32];
	char		 chunk[8][32];
	int		 nchunk;
};
static struct srmeta srs[8];
static int	 nsrs;

struct poke {
	uint64_t	 byte;
	uint8_t		 val[64];
	int		 n;
};
static struct poke pokes[MAXPOKE];
static int	 npokes;

static void
put16(uint8_t *p, uint16_t v)
{
	p[0] = v & 0xff;
	p[1] = v >> 8;
}

static void
put32(uint8_t *p, uint32_t v)
{
	put16(p, v & 0xffff);
	put16(p + 2, v >> 16);
}

static void
put64(uint8_t *p, uint64_t v)
{
	put32(p, (uint32_t)v);
	put32(p + 4, (uint32_t)(v >> 32));
}

static void
wsect(uint64_t sector, const void *buf, size_t len)
{
	if (pwrite(fd, buf, len, (off_t)(sector * secsize)) != (ssize_t)len)
		err(1, "write at sector %llu", (unsigned long long)sector);
}

static uint64_t
num(const char *s)
{
	char *end;
	unsigned long long v;

	if (strcmp(s, "end") == 0)
		return nsect;
	v = strtoull(s, &end, 0);
	if (*s == '\0' || *end != '\0')
		errx(1, "%s: not a number", s);
	return v;
}

static void
guid_bytes(const char *text, uint8_t *g)
{
	unsigned a, b, c, x[8];

	if (sscanf(text, "%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x", &a, &b, &c,
	    &x[0], &x[1], &x[2], &x[3], &x[4], &x[5], &x[6], &x[7]) != 11)
		errx(1, "%s: not a GUID", text);
	put32(g, a);
	put16(g + 4, (uint16_t)b);
	put16(g + 6, (uint16_t)c);
	for (a = 0; a < 8; a++)
		g[8 + a] = (uint8_t)x[a];
}

static const char *
gpt_type(const char *s)
{
	if (strcmp(s, "openbsd") == 0)
		return "824CC7A0-36A8-11E3-890A-952519AD3F61";
	if (strcmp(s, "efi") == 0)
		return "C12A7328-F81F-11D2-BA4B-00A0C93EC93B";
	if (strcmp(s, "linux") == 0)
		return "0FC63DAF-8483-4772-8E79-3D69D8477DE4";
	if (strcmp(s, "msdata") == 0)
		return "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7";
	return s;
}

static int
fstype(const char *s)
{
	static const struct {
		const char	*name;
		int		 type;
	} t[] = {
		{ "unused", FS_UNUSED }, { "swap", FS_SWAP },
		{ "4.2BSD", FS_BSDFFS }, { "MSDOS", FS_MSDOS },
		{ "ext2fs", FS_EXT2FS }, { "RAID", FS_RAID },
		{ "NTFS", FS_NTFS },
	};
	size_t i;

	for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
		if (strcmp(s, t[i].name) == 0)
			return t[i].type;
	return (int)num(s);
}

static void
mbr_entry(uint8_t *p, const struct mbrent *m)
{
	p[0] = m->active ? 0x80 : 0;
	p[4] = m->type;
	put32(p + 8, m->start);
	put32(p + 12, m->size);
}

static void
write_mbr(void)
{
	uint8_t *s;
	uint32_t ext = 0, ebr, next;
	int i, k;

	if ((s = calloc(1, secsize)) == NULL)
		err(1, NULL);
	if (gpt) {
		struct mbrent pm = { 1, 0xee, 1, 0, 0, 0 };

		pm.size = nsect - 1 > 0xffffffffULL ? 0xffffffffU :
		    (uint32_t)(nsect - 1);
		mbr_entry(s + 446, &pm);
	}
	for (i = 0; i < 4; i++) {
		if (!mbr[i].used)
			continue;
		mbr_entry(s + 446 + 16 * i, &mbr[i]);
		if (mbr[i].type == 0x05 || mbr[i].type == 0x0f)
			ext = mbr[i].start;
	}
	put16(s + 510, 0xaa55);
	wsect(0, s, secsize);

	for (k = 0; k < nlogical; k++) {
		struct mbrent l = logical[k], link = { 1, 0x05, 0, 0, 0, 0 };

		if (ext == 0)
			errx(1, "logical without an extended partition");
		ebr = k == 0 ? ext : logical[k].ebr != 0 ? logical[k].ebr :
		    logical[k].start - 1;
		memset(s, 0, secsize);
		l.start = logical[k].start - ebr;
		mbr_entry(s + 446, &l);
		if (k + 1 < nlogical) {
			next = logical[k + 1].ebr != 0 ? logical[k + 1].ebr :
			    logical[k + 1].start - 1;
			link.start = next - ext;
			link.size = logical[k + 1].start + logical[k + 1].size -
			    next;
			mbr_entry(s + 462, &link);
		}
		put16(s + 510, 0xaa55);
		wsect(ebr, s, secsize);
	}
	if (ext != 0 && nlogical == 0) {
		memset(s, 0, secsize);
		put16(s + 510, 0xaa55);
		wsect(ext, s, secsize);
	}
	free(s);
}

static void
write_gpt(void)
{
	uint8_t *ents, *hdr;
	uint64_t entsect, first, last, alt;
	size_t entlen = GPT_NENT * GPT_ENTSIZE;
	uint8_t *e;
	char g[40];
	int i, j;

	entsect = (entlen + secsize - 1) / secsize;
	first = 2 + entsect;
	alt = gptalt != 0 ? gptalt : nsect - 1;
	last = alt - 1 - entsect;
	if ((ents = calloc(entsect, secsize)) == NULL ||
	    (hdr = calloc(1, secsize)) == NULL)
		err(1, NULL);
	for (i = 0; i < GPT_NENT; i++) {
		if (!gptent[i].used)
			continue;
		e = ents + i * GPT_ENTSIZE;
		guid_bytes(gptent[i].type, e);
		snprintf(g, sizeof(g), "5E1F0000-0000-4000-8000-%012X", i + 1);
		guid_bytes(g, e + 16);
		put64(e + 32, gptent[i].start);
		put64(e + 40, gptent[i].start + gptent[i].size - 1);
		for (j = 0; gptent[i].name[j] != '\0' && j < 36; j++)
			put16(e + 56 + 2 * j, (uint8_t)gptent[i].name[j]);
	}

	/* Primary at LBA 1, entries at 2; backup entries just before alt. */
	memcpy(hdr, "EFI PART", 8);
	put32(hdr + 8, 0x10000);
	put32(hdr + 12, 92);
	put64(hdr + 40, first);
	put64(hdr + 48, last);
	guid_bytes("D15C7001-0000-4000-8000-000000000001", hdr + 56);
	put32(hdr + 80, GPT_NENT);
	put32(hdr + 84, GPT_ENTSIZE);
	put32(hdr + 88, dt_crc32(ents, entlen));

	put64(hdr + 24, 1);
	put64(hdr + 32, alt);
	put64(hdr + 72, 2);
	put32(hdr + 16, 0);
	put32(hdr + 16, dt_crc32(hdr, 92));
	wsect(1, hdr, secsize);
	wsect(2, ents, entsect * secsize);

	put64(hdr + 24, alt);
	put64(hdr + 32, 1);
	put64(hdr + 72, alt - entsect);
	put32(hdr + 16, 0);
	put32(hdr + 16, dt_crc32(hdr, 92));
	wsect(alt - entsect, ents, entsect * secsize);
	wsect(alt, hdr, secsize);
	free(ents);
	free(hdr);
}

static void
write_label(void)
{
	const size_t hdrlen = offsetof(struct disklabel, d_partitions);
	uint8_t *s;
	uint16_t sum = 0, *w;
	size_t i, len;
	uint64_t at = labelat;
	int k;

	if (at == 0) {
		at = 1;
		for (k = 0; k < GPT_NENT; k++)
			if (gpt && gptent[k].used &&
			    strcmp(gptent[k].type, gpt_type("openbsd")) == 0) {
				at = gptent[k].start + 1;
				break;
			}
		if (!gpt)
			for (k = 0; k < 4; k++)
				if (mbr[k].used && mbr[k].type == 0xa6) {
					at = mbr[k].start + 1;
					break;
				}
	}
	lab.d_magic = lab.d_magic2 = DISKMAGIC;
	lab.d_type = DTYPE_SCSI;
	strncpy(lab.d_typename, "SCSI disk", sizeof(lab.d_typename));
	strncpy(lab.d_packname, "test image", sizeof(lab.d_packname));
	lab.d_secsize = secsize;
	lab.d_nsectors = 63;
	lab.d_ntracks = 255;
	lab.d_secpercyl = 63 * 255;
	lab.d_ncylinders = (uint32_t)(nsect / lab.d_secpercyl);
	DL_SETDSIZE(&lab, nsect);
	lab.d_version = 1;
	lab.d_npartitions = MAXPARTITIONS;
	if (DL_GETPSIZE(&lab.d_partitions[RAW_PART]) == 0) {
		DL_SETPOFFSET(&lab.d_partitions[RAW_PART], 0);
		DL_SETPSIZE(&lab.d_partitions[RAW_PART], nsect);
	}
	len = hdrlen + MAXPARTITIONS * sizeof(struct partition);
	lab.d_checksum = 0;
	for (w = (uint16_t *)&lab, i = 0; i < len / 2; i++)
		sum ^= w[i];
	lab.d_checksum = sum;
	if ((s = calloc(1, secsize)) == NULL)
		err(1, NULL);
	memcpy(s + LABELOFFSET, &lab, len);
	wsect(at, s, secsize);
	free(s);
}

/* The softraid metadata (softraidvar.h version 6, packed), as S8b found. */
static void
write_sr(const struct srmeta *m)
{
	uint8_t *s;
	int i;

	if ((s = calloc(1, 1024)) == NULL)
		err(1, NULL);
	memcpy(s, "marcCRAM", 8);
	put32(s + 8, 6);
	for (i = 0; i < 16; i++)
		s[16 + i] = (uint8_t)(0x10 * (i % 16) + i % 16);
	/* One UUID for each volume: VDEV changes its last byte. */
	for (i = 0; m->vdev[i] != '\0'; i++)
		s[31] ^= (uint8_t)m->vdev[i];
	put32(s + 32, m->n);
	put32(s + 36, m->id);
	put32(s + 44, secsize);
	put32(s + 52, m->level);
	put64(s + 56, m->vsize);
	memcpy(s + 64, "OPENBSD", 7);
	snprintf((char *)s + 112, 32, "%s", m->vdev);
	put32(s + 148, 528);
	for (i = 0; i < m->nchunk; i++) {
		put32(s + 168 + 92 * i + 4, (uint32_t)i);
		snprintf((char *)s + 168 + 92 * i + 8, 32, "/dev/%s",
		    m->chunk[i]);
	}
	if (pwrite(fd, s, 1024, (off_t)((m->sector + 16) * secsize)) != 1024)
		err(1, "softraid");
	free(s);
}

/* zero BUF LEN: 1 if the LEN bytes of BUF are all zero. */
static int
zero(const char *buf, size_t len)
{
	size_t i;

	for (i = 0; i < len; i++)
		if (buf[i] != 0)
			return 0;
	return 1;
}

/*
 * A block of zeros goes to the image only where the image does not hold
 * zeros already, so that the image keeps its holes and needs less space
 * (filesystems from makefs are mostly zeros).
 */
static void
copy_file(const struct put *p)
{
	char buf[65536], old[65536];
	off_t off = (off_t)(p->sector * secsize);
	ssize_t n;
	int in;

	if ((in = open(p->file, O_RDONLY)) == -1)
		err(1, "%s", p->file);
	while ((n = read(in, buf, sizeof(buf))) > 0) {
		if (!zero(buf, (size_t)n) ||
		    pread(fd, old, (size_t)n, off) != n ||
		    !zero(old, (size_t)n))
			if (pwrite(fd, buf, (size_t)n, off) != n)
				err(1, "write %s", p->file);
		off += n;
	}
	if (n == -1)
		err(1, "%s", p->file);
	close(in);
}

int
main(int argc, char *argv[])
{
	char line[512], *w[16], *p;
	FILE *spec;
	int n, i, k, lineno = 0;

	if (argc != 3)
		errx(2, "usage: mkimg spec image");
	if ((spec = fopen(argv[1], "r")) == NULL)
		err(1, "%s", argv[1]);
	while (fgets(line, sizeof(line), spec) != NULL) {
		lineno++;
		if ((p = strchr(line, '#')) != NULL)
			*p = '\0';
		for (n = 0, p = line; n < 16 && (w[n] = strsep(&p, " \t\r\n"))
		    != NULL;)
			if (*w[n] != '\0')
				n++;
		if (n == 0)
			continue;
		if (nsect == 0 && strcmp(w[0], "size") != 0)
			errx(1, "line %d: the first line must be size", lineno);
		if (strcmp(w[0], "size") == 0 && n >= 2) {
			nsect = num(w[1]);
			if (n >= 3)
				secsize = (uint32_t)num(w[2]);
		} else if (strcmp(w[0], "mbr") == 0 && n >= 5) {
			k = (int)num(w[1]);
			if (k < 0 || k > 3)
				errx(1, "line %d: MBR entry %d", lineno, k);
			mbr[k].used = 1;
			mbr[k].type = (uint8_t)strtoul(w[2], NULL, 16);
			mbr[k].start = (uint32_t)num(w[3]);
			mbr[k].size = (uint32_t)num(w[4]);
			mbr[k].active = n >= 6 && strcmp(w[5], "active") == 0;
		} else if (strcmp(w[0], "logical") == 0 && n >= 4) {
			if (nlogical >= MAXLOG)
				errx(1, "line %d: too many logicals", lineno);
			logical[nlogical].used = 1;
			logical[nlogical].type = (uint8_t)strtoul(w[1], NULL, 16);
			logical[nlogical].start = (uint32_t)num(w[2]);
			logical[nlogical].size = (uint32_t)num(w[3]);
			if (n >= 5)
				logical[nlogical].ebr = (uint32_t)num(w[4]);
			nlogical++;
		} else if (strcmp(w[0], "mbrempty") == 0) {
			mbrempty = 1;
		} else if (strcmp(w[0], "gpt") == 0) {
			gpt = 1;
		} else if (strcmp(w[0], "gptpart") == 0 && n >= 5) {
			k = (int)num(w[1]);
			if (k < 0 || k >= GPT_NENT)
				errx(1, "line %d: GPT entry %d", lineno, k);
			gptent[k].used = 1;
			dt_strlcpy(gptent[k].type, gpt_type(w[2]),
			    sizeof(gptent[k].type));
			gptent[k].start = num(w[3]);
			gptent[k].size = num(w[4]);
			if (n >= 6)
				dt_strlcpy(gptent[k].name, w[5],
				    sizeof(gptent[k].name));
		} else if (strcmp(w[0], "gptbackup") == 0 && n >= 2) {
			gptalt = num(w[1]);
		} else if (strcmp(w[0], "label") == 0 && n >= 4) {
			haslabel = 1;
			for (i = 0; i < 8 && strlen(w[1]) == 16; i++) {
				char hx[3] = { w[1][2 * i], w[1][2 * i + 1], 0 };

				lab.d_uid[i] = (u_char)strtoul(hx, NULL, 16);
			}
			DL_SETBSTART(&lab, num(w[2]));
			DL_SETBEND(&lab, num(w[3]));
		} else if (strcmp(w[0], "labelat") == 0 && n >= 2) {
			labelat = num(w[1]);
		} else if (strcmp(w[0], "part") == 0 && n >= 5) {
			struct partition *pp;

			k = w[1][0] - 'a';
			if (k < 0 || k >= MAXPARTITIONS)
				errx(1, "line %d: letter %s", lineno, w[1]);
			pp = &lab.d_partitions[k];
			DL_SETPOFFSET(pp, num(w[2]));
			DL_SETPSIZE(pp, num(w[3]));
			pp->p_fstype = (u_int8_t)fstype(w[4]);
			/* As disklabel(8) and newfs leave them. */
			if (pp->p_fstype == FS_BSDFFS) {
				pp->p_fragblock =
				    DISKLABELV1_FFS_FRAGBLOCK(2048, 8);
				pp->p_cpg = 1;
			}
		} else if (strcmp(w[0], "put") == 0 && n >= 3) {
			if (nputs >= 32)
				errx(1, "line %d: too many puts", lineno);
			puts_[nputs].sector = num(w[1]);
			if ((puts_[nputs].file = strdup(w[2])) == NULL)
				err(1, NULL);
			nputs++;
		} else if (strcmp(w[0], "softraid") == 0 && n >= 8) {
			if (nsrs >= 8)
				errx(1, "line %d: too many softraid", lineno);
			srs[nsrs].sector = num(w[1]);
			srs[nsrs].level = strcmp(w[2], "C") == 0 ? 'C' :
			    (uint32_t)num(w[2]);
			srs[nsrs].id = (uint32_t)num(w[3]);
			srs[nsrs].n = (uint32_t)num(w[4]);
			srs[nsrs].vsize = num(w[5]);
			dt_strlcpy(srs[nsrs].vdev, w[6], sizeof(srs[nsrs].vdev));
			for (i = 7; i < n && i - 7 < 8; i++)
				dt_strlcpy(srs[nsrs].chunk[i - 7], w[i],
				    sizeof(srs[nsrs].chunk[0]));
			srs[nsrs].nchunk = i - 7;
			nsrs++;
		} else if (strcmp(w[0], "poke") == 0 && n >= 3) {
			if (npokes >= MAXPOKE)
				errx(1, "line %d: too many pokes", lineno);
			pokes[npokes].byte = num(w[1]);
			for (i = 2; i < n && i - 2 < 64; i++)
				pokes[npokes].val[i - 2] =
				    (uint8_t)strtoul(w[i], NULL, 16);
			pokes[npokes].n = i - 2;
			npokes++;
		} else
			errx(1, "line %d: %s: not understood", lineno, w[0]);
	}
	fclose(spec);

	if ((fd = open(argv[2], O_RDWR | O_CREAT | O_TRUNC, 0644)) == -1)
		err(1, "%s", argv[2]);
	if (ftruncate(fd, (off_t)(nsect * secsize)) == -1)
		err(1, "ftruncate");
	for (i = 0; i < nputs; i++)
		copy_file(&puts_[i]);
	if (gpt || mbrempty || mbr[0].used || mbr[1].used || mbr[2].used ||
	    mbr[3].used)
		write_mbr();
	if (gpt)
		write_gpt();
	if (haslabel)
		write_label();
	for (i = 0; i < nsrs; i++)
		write_sr(&srs[i]);
	for (i = 0; i < npokes; i++)
		if (pwrite(fd, pokes[i].val, (size_t)pokes[i].n,
		    (off_t)pokes[i].byte) != pokes[i].n)
			err(1, "poke");
	close(fd);
	return 0;
}
