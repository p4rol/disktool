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
 * disktool.h: the model of a disk, and the functions that fill it.
 *
 * A disk has an outer table (none, MBR or GPT) and, inside the OpenBSD
 * partition, a disklabel with up to 16 partitions. Sectors are always
 * counted from the start of the disk, as in the disklabel itself.
 */
#ifndef DISKTOOL_H
#define DISKTOOL_H

#include <stddef.h>
#include <stdint.h>

#define DT_VERSION	"1.1.0"

#define DT_MAXOUTER	192	/* 128 GPT entries, or 4 MBR + logical */
#define DT_MAXPART	16	/* disklabel partitions a to p */
#define DT_MAXWARN	32
#define DT_WARNLEN	160
#define DT_MAXFREE	64

/* The source of the sectors: a disk (device backend) or a file (image). */
struct dt_src {
	int		 fd;
	int		 image;		/* 1: a plain file */
	uint32_t	 secsize;
	uint64_t	 nsect;
	char		 name[256];	/* sd1, or the image path */
};

enum dt_table { DT_TAB_NONE, DT_TAB_MBR, DT_TAB_GPT };

/* One entry of the MBR (with logical partitions) or of the GPT. */
struct dt_outer {
	int		 index;		/* MBR 0-3, logical 4 and up; GPT 0-127 */
	uint8_t		 mbrtype;
	char		 type[40];	/* GPT type GUID as text */
	char		 guid[40];	/* GPT unique GUID as text */
	char		 name[112];	/* GPT name, UTF-8 */
	uint64_t	 start;
	uint64_t	 size;
	uint64_t	 attrs;		/* GPT attributes */
	int		 active;	/* MBR flag 0x80, or GPT "bootable" */
	int		 extended;	/* MBR extended partition (a container) */
	uint64_t	 ebr;		/* logical: the sector of its extended
					   boot record; extended: its start */
	int		 openbsd;	/* the OpenBSD partition of this disk */
	int		 letter;	/* label letter that shows it, or 0 */
	int		 plan;		/* DT_PLAN_*: what the queue does to it */
	int		 planfs;	/* DT_FS_* that the queue makes on it */
};

/* What a filesystem detector found in a partition. */
enum dt_fskind {
	DT_FS_NONE, DT_FS_FFS1, DT_FS_FFS2, DT_FS_FAT12, DT_FS_FAT16,
	DT_FS_FAT32, DT_FS_EXT2, DT_FS_EXT3, DT_FS_EXT4, DT_FS_NTFS
};

/* dt_fs.problem when the filesystem does not fit: check refuses it. */
#define DT_FS_TOOBIG	"the filesystem is larger than its partition"
struct dt_fs {
	int		 kind;
	int		 have_space;	/* size and free are known */
	uint64_t	 size;		/* bytes */
	uint64_t	 free;		/* bytes */
	char		 label[64];
	char		 uuid[40];	/* ext2 UUID, FAT volume ID; "" if none */
	char		 problem[96];	/* a fault seen in the superblock */
	/* ext2: the feature flags of the superblock. */
	uint32_t	 ext_compat;
	uint32_t	 ext_incompat;
	uint32_t	 ext_rocompat;
	/* FFS: the geometry that growfs works with (0: not known). */
	uint64_t	 ffs_frags;	/* fs_size */
	uint32_t	 ffs_fsize;
	uint32_t	 ffs_fpg;	/* fragments in a cylinder group */
	uint32_t	 ffs_dblkno;	/* first data fragment in a group */
};

/* softraid(4) metadata in a chunk (spike S8b), and the bio view of it. */
#define DT_SR_MAXCHUNK	8
#define DT_SR_DATA	528	/* sectors of 512 bytes before the volume */
struct dt_srmeta {
	int		 valid;		/* the magic is there */
	uint32_t	 version;
	uint32_t	 level;		/* 1, 'C' (CRYPTO) ... */
	uint32_t	 nchunk;
	uint32_t	 chunkid;
	uint32_t	 datablk;	/* the volume starts here in a chunk */
	uint64_t	 vsize;		/* sectors of the volume */
	char		 uuid[40];
	char		 vdev[32];	/* the disk of the volume, when last
					   attached */
	int		 nent;
	char		 chunk[DT_SR_MAXCHUNK][32];
	uint32_t	 cstatus[DT_SR_MAXCHUNK];
	char		 problem[64];
};

#define DT_BIO_MAXVOL	16
struct dt_biovol {
	char		 dev[16];	/* sd3 */
	int		 level;
	int		 status;	/* BIOC_SV* */
	uint64_t	 size;		/* bytes */
	int		 nchunk;
	char		 chunk[DT_SR_MAXCHUNK][24];	/* vnd0a */
	int		 cstatus[DT_SR_MAXCHUNK];	/* BIOC_SD* */
};
struct dt_bio {
	int		 ok;		/* 0: the volumes are not known */
	int		 nvol;
	struct dt_biovol vol[DT_BIO_MAXVOL];
};

enum dt_origin { DT_OWN, DT_FROM_OUTER, DT_STALE };

/* Uses: the partition holds data that the running system uses. */
#define DT_USE_MOUNTED	0x01
#define DT_USE_SWAP	0x02
#define DT_USE_RAID	0x04

/* What the queue does to an entry or partition (the preview shows it). */
#define DT_PLAN_NEW	0x01	/* made by the queue */
#define DT_PLAN_FORMAT	0x02	/* a new filesystem (planfs) */
#define DT_PLAN_CHECK	0x04	/* the filesystem is checked */
#define DT_PLAN_REPAIR	0x08	/* ... and repaired */
#define DT_PLAN_CHANGED	0x10	/* type, flags or mount point changed */
#define DT_PLAN_RESIZE	0x20	/* a new size */
#define DT_PLAN_MOVE	0x40	/* a new start: the data moves */
#define DT_PLAN_COPY	0x80	/* made by a copy, with the data */
#define DT_PLAN_SOFTRAID 0x100	/* a chunk of a new softraid volume */
#define DT_PLAN_ATTACH	0x200	/* its softraid volume is attached */
#define DT_PLAN_DETACH	0x400	/* its softraid volume is detached */
#define DT_PLAN_RELABEL	0x800	/* a new label for its filesystem */
#define DT_PLAN_UUID	0x1000	/* a new UUID or volume ID */
#define DT_PLAN_RECOVER	0x2000	/* recovered: the data stays (Phase 13) */

/* Issues found in the layout. */
#define DT_ISS_OVERLAP	0x01	/* overlaps another partition */
#define DT_ISS_INUSE	0x02	/* overlaps a partition in use */
#define DT_ISS_OUTSIDE	0x04	/* not inside the OpenBSD area */
#define DT_ISS_PASTEND	0x08	/* goes past the end of the disk */
#define DT_ISS_ONC	0x10	/* lies on a filesystem that is on c */

struct dt_part {
	int		 letter;	/* 'a' to 'p'; 0: not in the label */
	uint64_t	 off;
	uint64_t	 size;
	uint8_t		 fstype;	/* FS_* from <sys/disklabel.h> */
	uint8_t		 fragblock;
	uint16_t	 cpg;
	int		 origin;	/* enum dt_origin */
	int		 outer;		/* index in outer[] for DT_FROM_OUTER */
	int		 use;		/* DT_USE_* */
	int		 issues;	/* DT_ISS_* */
	char		 overlaps[DT_MAXPART + 1];	/* letters */
	int		 busy;		/* the first letter in use that it
					   overlaps, or 0 */
	char		 mount[96];	/* mount point, mounted or in fstab */
	int		 mounted;	/* mount[] is where it is mounted now */
	struct dt_fs	 fs;
	int		 plan;		/* DT_PLAN_* */
	int		 planfs;	/* DT_FS_* that the queue makes on it */
	struct dt_srmeta sr;		/* fstype RAID: the softraid metadata */
	char		 srdev[16];	/* attached: the disk of its volume */
	int		 srstatus;	/* attached: BIOC_SD* */
	char		 srbusy[96];	/* attached: why its volume is in use
					   (a mount or swap), or "" */
};

struct dt_free {
	uint64_t	 start;
	uint64_t	 size;
	int		 logical;	/* in the extended entry of an MBR */
};

struct dt_disk {
	char		 name[256];
	int		 image;
	uint32_t	 secsize;
	uint64_t	 nsect;

	int		 table;		/* enum dt_table */
	int		 nouter;
	struct dt_outer	 outer[DT_MAXOUTER];
	struct dt_fs	 outerfs[DT_MAXOUTER];
	char		 diskguid[40];
	uint64_t	 gpt_alt;	/* LBA of the backup GPT header */
	uint64_t	 gpt_first;	/* first and last usable LBA */
	uint64_t	 gpt_last;
	uint64_t	 gpt_partlba;	/* LBA of the primary entries */
	uint32_t	 gpt_nent;	/* number of entries */
	uint32_t	 gpt_entsize;	/* bytes in one entry */
	int		 obsd;		/* index of the OpenBSD entry, or -1 */

	int		 haslabel;
	uint64_t	 labelsect;
	char		 duid[17];
	char		 typename[17];
	char		 packname[17];
	uint64_t	 bstart;	/* the OpenBSD area */
	uint64_t	 bend;
	int		 npart;
	struct dt_part	 part[DT_MAXPART];

	int		 nofree;	/* free space of the outer table */
	struct dt_free	 ofree[DT_MAXFREE];
	int		 nlfree;	/* free space of the OpenBSD area */
	struct dt_free	 lfree[DT_MAXFREE];

	int		 nwarn;
	char		 warn[DT_MAXWARN][DT_WARNLEN];
	int		 nwarn_read;	/* warnings from reading; the rest come
					   from dt_disk_check, which makes them
					   again each time */
	int		 newtable;	/* the queue makes a new MBR or GPT */
	int		 newlabel;	/* the queue makes a new disklabel */
	int		 planboot;	/* the queue runs installboot */
	int		 isvol;		/* a softraid volume: vol */
	struct dt_biovol vol;
	int		 unplugged;	/* the screen: the disk went away, and
					   its queue stays (D21) */
	char		 waits[18];	/* unplugged: the DUID of the
					   different disk that waits, "-"
					   for none (D26) */
	char		 unread[128];	/* the screen: why a refresh could not
					   read the disk; it shows the disk as
					   read before */
	int		 labelback;	/* the queue recovers the OpenBSD entry:
					   its disklabel shows after Apply */
	int		 biosboot;	/* sector 0 of the OpenBSD entry holds
					   biosboot: the disk boots by MBR */
};

/* io.c */
struct disklabel;
int		 dt_open_disk(const char *, struct dt_src *, char *, size_t);
int		 dt_open_image(const char *, uint32_t, struct dt_src *, char *,
		    size_t);
int		 dt_open_rw(const struct dt_disk *, struct dt_src *, char *,
		    size_t);
int		 dt_read(const struct dt_src *, uint64_t, uint64_t, void *);
int		 dt_read_bytes(const struct dt_src *, uint64_t, size_t, void *);
int		 dt_write(const struct dt_src *, uint64_t, uint64_t,
		    const void *);
int		 dt_reload(const struct dt_src *, char *, size_t);
int		 dt_getlabel(const struct dt_src *, struct disklabel *);
int		 dt_putlabel(const struct dt_src *, uint64_t,
		    struct disklabel *, char *, size_t);
void		 dt_close(struct dt_src *);
int		 dt_allowed(const char *, char *, size_t);

/* write.c: the sectors of the tables, built from the model. */
#define DT_GPT_NENT	128
#define DT_GPT_ENTSIZE	128
struct dt_gptbuf {
	uint8_t		*ents;		/* the entries, entsect sectors */
	uint64_t	 entsect;
	uint8_t		*pri;		/* the primary header, one sector */
	uint8_t		*bak;		/* the backup header */
	uint64_t	 pentlba;	/* where the copies go */
	uint64_t	 balt;
	uint64_t	 bentlba;
};
void		 dt_new_ids(struct dt_disk *);
int		 dt_mbr_build(const struct dt_disk *, const uint8_t *, uint8_t *,
		    char *, size_t);
int		 dt_gpt_build(const struct dt_disk *, struct dt_gptbuf *, char *,
		    size_t);
void		 dt_gpt_free(struct dt_gptbuf *);
uint64_t	 dt_gpt_entsect(const struct dt_disk *);
void		 dt_label_default(const struct dt_disk *, struct disklabel *);
int		 dt_label_parse(const uint8_t *, uint32_t, struct disklabel *);
void		 dt_label_fill(const struct dt_disk *, struct disklabel *);
void		 dt_label_sector(const struct disklabel *, uint8_t *, uint32_t);
void		 dt_label_text(const struct disklabel *, const char *, char *,
		    size_t);
void		 dt_label_checksum(struct disklabel *);
int		 dt_outer_equal(const struct dt_disk *, const struct dt_disk *,
		    char *, size_t);
int		 dt_label_equal(const struct dt_disk *, const struct dt_disk *,
		    char *, size_t);
int		 dt_tables_equal(const struct dt_disk *, const struct dt_disk *,
		    char *, size_t);

/* mbr.c */
int		 dt_mbr_valid(const uint8_t *);
int		 dt_mbr_protective(const uint8_t *, uint64_t, const char **);
int		 dt_mbr_read(const struct dt_src *, const uint8_t *,
		    struct dt_disk *);
int		 dt_mbr_isext(uint8_t);
int		 dt_ext_slot(const struct dt_disk *);
int		 dt_logical(const struct dt_disk *, int);
int		 dt_logical_order(const struct dt_disk *, int *, int);
const char	*dt_logical_bad(const struct dt_disk *);
int		 dt_logical_fix(struct dt_disk *, char *, size_t);
void		 dt_logical_room(const struct dt_disk *, int, uint64_t *,
		    uint64_t *);
int		 dt_ebr_in(const struct dt_disk *, uint64_t);
int		 dt_ebr_build(const struct dt_disk *, int,
		    const struct dt_disk *, const uint8_t *, uint8_t *,
		    uint64_t *);

/* gpt.c */
int		 dt_gpt_read(const struct dt_src *, struct dt_disk *);

/* label.c */
int		 dt_label_read(const struct dt_src *, struct dt_disk *);

/* fsinfo.c */
void		 dt_fs_probe(const struct dt_src *, uint64_t, uint64_t,
		    struct dt_fs *);
const char	*dt_fs_name(int);

/*
 * find.c: filesystems and tables that no entry holds (Phase 13). The search
 * only reads.
 */
#define DT_MAXFOUND	64
enum dt_foundkind { DT_FOUND_FS, DT_FOUND_LABEL, DT_FOUND_GPT };
struct dt_found {
	int		 kind;		/* enum dt_foundkind */
	int		 fs;		/* DT_FS_*, or DT_FS_SWAP_LINUX */
	uint64_t	 start;		/* sectors */
	uint64_t	 size;
	char		 label[64];
	char		 text[160];	/* more: "last mounted on /home" */
	char		 why[96];	/* why recover cannot take it, or "" */
};
#define DT_FS_SWAP_LINUX 100	/* a dt_found.fs only: Linux swap */
#define DT_FS_LABEL_FOUND 101	/* a dt_finds.gptfs only: a disklabel */
struct dt_finds {
	int		 whole;		/* the whole disk, not the free space */
	uint64_t	 looked;	/* sectors in the places searched */
	uint64_t	 places;	/* the places read */
	int		 stopped;	/* the callback stopped the search */
	int		 n;
	int		 more;		/* finds past DT_MAXFOUND */
	struct dt_found	 f[DT_MAXFOUND];
	/* DT_FOUND_GPT: the entries, and what each one holds (DT_FS_*). */
	int		 ngpt;
	struct dt_outer	 gpt[128];
	int		 gptfs[128];
};
typedef int	(*dt_find_cb)(uint64_t, uint64_t, int, void *);
int		 dt_find(const struct dt_src *, const struct dt_disk *, int,
		    dt_find_cb, void *, struct dt_finds *);
const char	*dt_found_name(const struct dt_found *);
int		 dt_found_held(const struct dt_disk *, const struct dt_found *);

/* model.c */
int		 dt_disk_read(const struct dt_src *, struct dt_disk *);
void		 dt_disk_check(struct dt_disk *);

/* use.c */
struct dt_use;
struct dt_uses {
	int		 n;
	struct dt_use	*u;
	struct dt_bio	 bio;		/* the softraid volumes */
};
int		 dt_uses_load(struct dt_uses *);
void		 dt_uses_apply(const struct dt_uses *, struct dt_disk *);
void		 dt_uses_free(struct dt_uses *);

/* softraid.c */
void		 dt_sr_probe(const struct dt_src *, uint64_t, uint64_t,
		    struct dt_srmeta *);
const char	*dt_sr_level(uint32_t);
const char	*dt_bio_vstatus(int);
const char	*dt_bio_cstatus(int);
void		 dt_bio_start(void);
void		 dt_bio_query(struct dt_bio *);
const struct dt_biovol *dt_bio_volume(const struct dt_bio *, const char *);
const struct dt_biovol *dt_bio_chunk(const struct dt_bio *, const char *,
		    int, int *);
void		 dt_bio_apply(const struct dt_bio *, struct dt_disk *);

/* show.c */
void		 dt_show(const struct dt_disk *, int);

/* view.c: rows of the table, segments of the bar, notes, info. */
enum dt_rowkind {
	DT_ROW_DISK, DT_ROW_OUTER, DT_ROW_PART, DT_ROW_LABEL, DT_ROW_OFREE,
	DT_ROW_LFREE
};
struct dt_row {
	int		 kind;		/* enum dt_rowkind */
	int		 index;		/* in outer[], part[], ofree[], lfree[] */
	int		 depth;		/* indent level in the table */
	uint64_t	 start;
	uint64_t	 size;
};
#define DT_MAXROW	(2 + DT_MAXOUTER + DT_MAXPART + 2 * DT_MAXFREE)
struct dt_seg {
	int		 x0, x1;	/* cells x0 to x1 - 1 */
	int		 row;		/* index in the rows */
};
#define DT_INFOLEN	256
#define DT_MAXINFO	(24 + DT_MAXWARN)
void		 dt_outer_type(const struct dt_disk *, int, char *, size_t);
void		 dt_outer_notes(const struct dt_disk *, int, char *, size_t);
void		 dt_vol_line(const struct dt_disk *, char *, size_t);
void		 dt_sr_line(const struct dt_part *, char *, size_t);
void		 dt_part_notes(const struct dt_disk *, const struct dt_part *,
		    char *, size_t);
int		 dt_view_rows(const struct dt_disk *, struct dt_row *, int);
void		 dt_row_name(const struct dt_disk *, const struct dt_row *,
		    char *, size_t);
void		 dt_row_type(const struct dt_disk *, const struct dt_row *,
		    char *, size_t);
const struct dt_fs *dt_row_fs(const struct dt_disk *, const struct dt_row *);
void		 dt_row_flag(const struct dt_disk *, const struct dt_row *,
		    char *, size_t, int *);
void		 dt_row_notes(const struct dt_disk *, const struct dt_row *,
		    char *, size_t);
int		 dt_view_bar(const struct dt_disk *, const struct dt_row *, int,
		    int, struct dt_seg *, int);
int		 dt_bar_marked(const struct dt_disk *, const struct dt_row *, int,
		    int);
void		 dt_seg_text(const struct dt_disk *, const struct dt_row *,
		    char *, size_t);
int		 dt_view_info(const struct dt_disk *, const struct dt_row *,
		    char *, size_t, char (*)[DT_INFOLEN], int);

/* ops.c: the operations of the queue, as in a FILE (no I/O). */
#define DT_MAXOPS	64
enum dt_opkind {
	DT_OP_INIT, DT_OP_CREATE, DT_OP_DELETE, DT_OP_TYPE, DT_OP_FLAGS,
	DT_OP_MOUNT, DT_OP_FORMAT, DT_OP_CHECK, DT_OP_RESIZE, DT_OP_FIXEND,
	DT_OP_AREA, DT_OP_MOVE, DT_OP_COPY, DT_OP_AUTO, DT_OP_INSTALLBOOT,
	DT_OP_SOFTRAID, DT_OP_ATTACH, DT_OP_DETACH, DT_OP_RELABEL,
	DT_OP_DUID, DT_OP_UUID, DT_OP_RECOVER
};

/* A chunk of a softraid operation: on the disk of the queue, or not. */
#define DT_SR_MAXWITH	3
struct dt_chunkref {
	char		 disk[256];	/* its disk; "": the disk of the queue */
	int		 letter;
	uint64_t	 off;
	uint64_t	 len;
	uint32_t	 secsize;
	uint8_t		 fstype;
	int		 use;		/* DT_USE_* */
	char		 srdev[16];	/* attached: the disk of its volume */
	int		 srvalid;	/* it holds softraid metadata: */
	uint32_t	 srlevel;
	uint32_t	 srnchunk;
	uint32_t	 srchunkid;
	char		 sruuid[40];
	char		 srproblem[64];
};

/* The source of a copy: on this disk, or on another one. */
struct dt_srcpart {
	char		 disk[256];	/* its disk: sd2, or an image */
	char		 name[16];	/* a, gpt1, mbr0 */
	int		 letter;	/* a letter, or 0 */
	int		 entry;		/* an MBR or GPT entry, or -1 */
	int		 dev;		/* the letter of its device, or 0 */
	uint64_t	 off;
	uint64_t	 len;
	uint32_t	 secsize;
	int		 table;		/* of entry */
	uint8_t		 fstype;
	uint8_t		 fragblock;
	uint16_t	 cpg;
	uint8_t		 mbrtype;
	char		 type[40];	/* GPT type GUID */
	struct dt_fs	 fs;
	uint64_t	 label;		/* the label sector of its disk */
};
struct dt_op {
	int		 kind;		/* enum dt_opkind */
	char		 text[256];	/* the line, one blank between words */
	int		 letter;	/* a disklabel partition, or 0 */
	int		 entry;		/* an MBR or GPT entry, or -1 */
	int		 table;		/* of entry, or of init */
	char		 size[32];
	char		 at[32];
	char		 start[32];	/* area start= */
	char		 end[32];	/* area end= */
	int		 fstype;	/* FS_*, or -1 */
	int		 fs;		/* DT_FS_*, or -1 */
	char		 mount[96];
	int		 hasmount;
	char		 vlabel[32];	/* label of the filesystem */
	int		 hasvlabel;
	char		 type[48];	/* MBR or GPT type, as written */
	char		 name[40];	/* GPT name */
	int		 hasname;
	int		 active;	/* -1: not given */
	int		 bootable;	/* -1: not given */
	int		 repair;
	char		 from[256];	/* copy: the other disk, or "" */
	int		 to_letter;	/* copy: the new partition */
	int		 to_entry;
	int		 to_table;
	uint64_t	 ram;		/* auto: bytes of RAM, 0: not given */
	char		 fstabfile[256];	/* auto: the new system's fstab */
	int		 level;		/* softraid: 1 or 'C'; attach: found */
	char		 passfile[256];	/* softraid, attach of CRYPTO */
	int		 nchunk;	/* softraid, attach: chunk[0] is the
					   target, the rest come from with= */
	struct dt_chunkref chunk[DT_SR_MAXWITH + 1];
	char		 vdev[16];	/* detach: the volume */
	char		 newduid[17];	/* duid: the new DUID */
	int		 nofstab;	/* duid fstab=no */
	int		 found;		/* recover: DT_FS_*, DT_FS_LABEL_FOUND */
	int		 area;		/* move: of the OpenBSD entry, with its
					   disklabel and letters */
	int		 bootagain;	/* move of the OpenBSD entry: installboot
					   again, as the disk boots by MBR */

	/* Found by dt_op_apply(), for the steps. */
	int		 slot;		/* index in part[] or outer[] */
	uint64_t	 off;
	uint64_t	 len;
	int		 was_fstype;
	int		 was_fs;
	char		 was[96];	/* the old mount point */
	int		 dropped;	/* the letter a delete took away */
	int		 added;		/* the letter a format or check gave an
					   entry, for newfs and fsck */
	uint64_t	 was_len;	/* resize: the old size */
	uint64_t	 fs_bytes;	/* resize of FFS: what growfs makes */
	uint64_t	 was_off;	/* move: the old start */
	uint64_t	 keepebr;	/* move of a logical entry: its old
					   EBR, which the data goes over;
					   0 when none */
	struct dt_srcpart src;		/* copy: what it copies */
	int		 layout;	/* auto: the table of dt_auto_layout */
	uint64_t	 ramused;	/* auto: the RAM it was made for */
	char		 autoletters[DT_MAXPART + 1];	/* auto: the new letters */
};
struct dt_queue {
	const struct dt_disk *base;	/* the disk as read */
	int		 n;
	struct dt_op	 op[DT_MAXOPS];
	/* The other disks, for a copy from one: NULL, none. */
	int		(*find)(void *, const char *, const struct dt_disk **,
			    char *, size_t);
	void		*find_arg;
};
int		 dt_op_parse(const char *, struct dt_op *, char *, size_t);
int		 dt_op_apply(struct dt_disk *, struct dt_op *, char *, size_t);
int		 dt_op_steps(const struct dt_disk *, const struct dt_disk *,
		    const struct dt_op *, char (*)[DT_INFOLEN], int);
void		 dt_queue_init(struct dt_queue *, const struct dt_disk *);
int		 dt_queue_add(struct dt_queue *, const char *, struct dt_disk *,
		    char *, size_t);
int		 dt_queue_preview(struct dt_queue *, struct dt_disk *);
const char	*dt_now_refused(const struct dt_disk *, const struct dt_part *,
		    int, char *, size_t);
void		 dt_set_duids(const char *);
int		 dt_new_duid(char *, size_t);
int		 dt_fstab_duid(const char *, const char *, const char *, char *,
		    size_t);
int		 dt_queue_replay(struct dt_queue *, const struct dt_disk *,
		    struct dt_disk *, char *, size_t);
void		 dt_outer_typearg(const struct dt_disk *, int, char *, size_t);
uint64_t	 dt_resize_room(const struct dt_disk *, int, int);
int		 dt_ext2_any_fstype(const struct dt_disk *, int);
int		 dt_copy_source(const struct dt_disk *, struct dt_op *, char *,
		    size_t);
int		 dt_chunk_fill(const struct dt_disk *, struct dt_chunkref *,
		    char *, size_t);
int		 dt_sr_other(const struct dt_op *, int, const char *);
int		 dt_move_tables(struct dt_disk *, int, int, uint64_t, char *,
		    size_t);
void		 dt_move_area(struct dt_disk *, uint64_t, uint64_t);
int		 dt_own_letter(const struct dt_part *);
int		 dt_checked_fs(int);
void		 dt_move_room(const struct dt_disk *, int, int, uint64_t *,
		    uint64_t *);
int		 dt_amount(const struct dt_disk *, const char *, uint64_t *,
		    char *, size_t);
uint64_t	 dt_move_chunk(uint32_t);
int		 dt_fat_spc(int, uint64_t, uint32_t, char *, size_t);
uint32_t	 dt_fat_size(int, uint64_t, uint32_t, int);
void		 dt_set_physmem(uint64_t);
uint64_t	 dt_physmem(void);
int		 dt_auto_fstab(const struct dt_disk *, const struct dt_op *,
		    const char *, char *, size_t);
int		 dt_boot_entry(const struct dt_disk *);
int		 dt_recover_lines(const struct dt_disk *, const struct dt_finds *,
		    int, char (*)[DT_INFOLEN], int);
const char	*dt_found_word(int);

/* auto.c: the automatic layout of disklabel(8). */
int		 dt_auto_layout(const struct dt_disk *, uint64_t,
		    struct dt_part *, int *, int *);
#define DT_E2FSCK	"/usr/local/sbin/e2fsck"
#define DT_RESIZE2FS	"/usr/local/sbin/resize2fs"
#define DT_E2LABEL	"/usr/local/sbin/e2label"
#define DT_FATLABEL	"/usr/local/sbin/fatlabel"
#define DT_TUNE2FS	"/usr/local/sbin/tune2fs"
#define DT_MLABEL	"/usr/local/bin/mlabel"
const char	*dt_e2fsck(void);
const char	*dt_resize2fs(void);
const char	*dt_e2label(void);
const char	*dt_fatlabel(void);
const char	*dt_tune2fs(void);
const char	*dt_mlabel(void);
int		 dt_mount_now(const struct dt_disk *, const struct dt_part *,
		    const char *, int, char *, size_t);
int		 dt_umount_now(const struct dt_part *, char *, size_t);
int		 dt_swap_now(const struct dt_disk *, const struct dt_part *, int,
		    char *, size_t);

/* exec.c: Apply. */
struct dt_run {
	char		 target[1024];	/* /dev/rsd1c, or the image's full path */
	char		 backups[1024];	/* the folder of the backups */
	char		 journal[1024];	/* the journal of a move */
	char		 fstab[1024];	/* /etc/fstab */
	char		 dir[1024];	/* the backup of this run, once made */
	int		 fstab_saved;
	uint8_t		 mbrcode[446];	/* the boot code of /usr/mdec/mbr */
	int		 hasmbrcode;
	const struct dt_uses *uses;	/* NULL: load them again for each step */
};
void		 dt_run_init(struct dt_run *, const struct dt_disk *);
int		 dt_apply_check(const struct dt_disk *, const struct dt_queue *,
		    char *, size_t);
int		 dt_apply(struct dt_run *, struct dt_disk *,
		    const struct dt_queue *);
#define DT_MAXRANGE	192
#define DT_MAXTIMES	(1 << 20)	/* pieces of one range that repeats */
struct dt_range {
	char		 file[40];	/* in the backup folder */
	uint64_t	 first;
	uint64_t	 count;
	/*
	 * A range that repeats (Phase 12): times pieces of count sectors, at
	 * first, first + step, ...; the file holds them one after the other.
	 * A plain range has times 1.
	 */
	uint64_t	 step;
	uint64_t	 times;
};
struct dt_backup {
	char		 disk[256];	/* sd1, or the image */
	int		 image;
	uint32_t	 secsize;
	uint64_t	 nsect;
	char		 duid[17];
	int		 nrange;
	struct dt_range	 r[DT_MAXRANGE];
};
int		 dt_backup_read(const char *, struct dt_backup *, char *,
		    size_t);
int		 dt_restore(struct dt_run *, const struct dt_backup *,
		    const char *, struct dt_disk *);
int		 dt_resume(struct dt_run *, struct dt_disk *, int);

/* move.c: the data of a move, with its journal (plan, 5.3). */
enum dt_jstate { DT_J_COPY, DT_J_BACK, DT_J_TABLES };
struct dt_journal {
	char		 path[1024];
	int		 fd;		/* open while it is written */
	char		 disk[256];
	int		 image;
	uint32_t	 secsize;
	uint64_t	 nsect;
	char		 duid[17];
	char		 op[256];	/* the line of the queue */
	int		 letter;	/* what moves: a letter, or an entry */
	int		 entry;
	int		 table;
	int		 fs;		/* DT_FS_* */
	uint64_t	 src;
	uint64_t	 dst;
	uint64_t	 len;
	uint64_t	 chunk;		/* sectors */
	int		 buffered;	/* each chunk goes in the journal first */
	uint64_t	 keep;		/* the label sector: never written */
	uint64_t	 area;		/* a move of the OpenBSD entry: the old
					   start of its area; else UINT64_MAX */
	int		 boot;		/* installboot again after it */
	int		 ebr;		/* a logical entry: keep is its old
					   extended boot record, and its data
					   waits in the journal */
	/* The state, in two slots that are written in turn. */
	uint64_t	 seq;
	int		 state;		/* enum dt_jstate */
	uint64_t	 done;		/* chunks copied; or put back */
	uint64_t	 total;		/* back: the chunks that were copied */
};
int		 dt_journal_read(const char *, struct dt_journal *, int, char *,
		    size_t);
int		 dt_journal_start(struct dt_journal *, char *, size_t);
int		 dt_journal_state(struct dt_journal *, int, uint64_t, uint64_t,
		    char *, size_t);
int		 dt_journal_remove(struct dt_journal *, char *, size_t);
uint64_t	 dt_journal_chunks(const struct dt_journal *);
int		 dt_journal_where(const struct dt_journal *,
		    char (*)[DT_INFOLEN], int);
int		 dt_move_copy(const struct dt_src *, struct dt_journal *, char *,
		    size_t);
int		 dt_move_back(const struct dt_src *, struct dt_journal *, char *,
		    size_t);
int		 dt_move_saved(const struct dt_src *, struct dt_journal *, char *,
		    size_t);
int		 dt_copy_blocks(const struct dt_src *, uint64_t, uint64_t,
		    const struct dt_src *, uint64_t, uint64_t, uint64_t, char *,
		    size_t);
int		 dt_sync(const struct dt_src *, char *, size_t);
int		 dt_flusher_start(const char *const *, int, const char *, char *,
		    size_t);
int		 dt_flusher_add(const char *, char *, size_t);
void		 dt_flusher_drop(const char *);
#ifdef DT_TEST
void		 dt_stop_here(int);
void		 dt_stop_reset(void);
int		 dt_test_run(char *const [], char *, size_t);
#endif

/* tui.c */
void		 dt_tui_start(void);
void		 dt_tui_stop(void);
int		 dt_tui(struct dt_disk *, int, int);

/* watch.c: the disks that come and go (D21, D23). */
struct dt_dname {
	char		 name[16];
	char		 duid[17];	/* "" when the disk has none */
};
int		 dt_dnames_parse(const char *, struct dt_dname *, int);
int		 dt_dnames_find(const struct dt_dname *, int, const char *);
int		 dt_watch_start(int);
int		 dt_watch_read(int, char *, size_t);

/* progress.c */
enum dt_prog_tool {
	DT_PROG_TIME, DT_PROG_NEWFS, DT_PROG_EXT2, DT_PROG_FSCK,
	DT_PROG_E2FSCK, DT_PROG_RESIZE2FS
};
struct dt_prog {
	int		 tool;		/* enum dt_prog_tool */
	char		 name[32];	/* of the tool */
	char		 target[128];	/* its last argument */
	int		 total;		/* groups: newfs, newfs_ext2fs */
	int		 done;		/* backups so far */
	int		 header;	/* the list of backups has started */
	int		 indigit;
	int		 phase;		/* fsck_ffs */
	int		 pass;		/* e2fsck, resize2fs */
	int		 pct;		/* e2fsck; -1: none yet */
	int		 nx;		/* resize2fs: X of this pass */
	int		 xmode;		/* resize2fs: after the backspaces */
	int		 hidden;	/* between ^A and ^B */
	char		 seg[256];	/* text since the last control
					   character */
	size_t		 seglen;
	char		 line[512];	/* the line as a terminal shows it */
	size_t		 len, pos;
};
void		 dt_prog_init(struct dt_prog *, char *const []);
void		 dt_prog_feed(struct dt_prog *, const char *, size_t,
		    void (*)(const char *, void *), void *);
void		 dt_prog_flush(struct dt_prog *, void (*)(const char *, void *),
		    void *);
void		 dt_prog_text(const struct dt_prog *, long, char *, size_t);

/* util.c */
uint16_t	 dt_le16(const uint8_t *);
uint32_t	 dt_le32(const uint8_t *);
uint64_t	 dt_le64(const uint8_t *);
uint32_t	 dt_crc32(const void *, size_t);
void		 dt_human(uint64_t, char *, size_t);
void		 dt_guid_text(const uint8_t *, char *, size_t);
int		 dt_devname(const char *, char *, size_t, int *);
void		 dt_warn(struct dt_disk *, const char *, ...)
		    __attribute__((__format__(__printf__, 2, 3)));
const char	*dt_fstype_name(int);
const char	*dt_dktype_name(unsigned);
int		 dt_fstype_parse(const char *);
const char	*dt_mbr_name(uint8_t);
const char	*dt_gpt_name(const char *);
void		 dt_strlcpy(char *, const char *, size_t);

#endif
