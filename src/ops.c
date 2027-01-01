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
 * ops.c: the operations of the queue, with no I/O. An operation is one line
 * of text, "OP TARGET key=value ...", the same in a FILE, in the queue of
 * the screen and in "disktool apply". dt_op_parse() reads a line;
 * dt_op_apply() checks it against a model and changes the model, so that
 * the model after the last operation is the preview; dt_op_steps() gives
 * the steps that Apply will run, as text.
 *
 * The rules of the plan, section 1, rule 4: nothing in use, and nothing on
 * top of data in use, is deleted, formatted, given a new type or checked.
 */
#include <sys/types.h>
#include <sys/disklabel.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "disktool.h"

#define FS_SWAPFS	100	/* "fs=swap": fstype swap, nothing to make */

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
what(int table)
{
	return table == DT_TAB_GPT ? "GPT" : "MBR";
}

/* Partition types by short name, for "create" and "type". */
static const struct {
	const char	*name;
	uint8_t		 mbr;
	const char	*guid;
} types[] = {
	{ "openbsd", 0xa6, "824CC7A0-36A8-11E3-890A-952519AD3F61" },
	{ "efi", 0xef, "C12A7328-F81F-11D2-BA4B-00A0C93EC93B" },
	{ "msdata", 0x0c, "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7" },
	{ "linux", 0x83, "0FC63DAF-8483-4772-8E79-3D69D8477DE4" },
	{ "swap", 0x82, "0657FD6D-A4AB-43C4-84E5-0933C84B4F4F" },
};
#define NTYPES	(sizeof(types) / sizeof(types[0]))

/* What recover takes in found=: what disktool find saw (Phase 13). */
static const struct {
	const char	*name;
	int		 kind;
} foundnames[] = {
	{ "ffs1", DT_FS_FFS1 }, { "ffs2", DT_FS_FFS2 },
	{ "fat12", DT_FS_FAT12 }, { "fat16", DT_FS_FAT16 },
	{ "fat32", DT_FS_FAT32 }, { "ext2", DT_FS_EXT2 },
	{ "ext3", DT_FS_EXT3 }, { "ext4", DT_FS_EXT4 },
	{ "disklabel", DT_FS_LABEL_FOUND },
};

/* The word of found= for kind, or NULL: recover does not take it. */
const char *
dt_found_word(int kind)
{
	size_t i;

	for (i = 0; i < sizeof(foundnames) / sizeof(foundnames[0]); i++)
		if (foundnames[i].kind == kind)
			return foundnames[i].name;
	return NULL;
}

static const struct {
	const char	*name;
	int		 kind;
} fsnames[] = {
	{ "ffs1", DT_FS_FFS1 }, { "ffs2", DT_FS_FFS2 }, { "fat16", DT_FS_FAT16 },
	{ "fat32", DT_FS_FAT32 }, { "ext2", DT_FS_EXT2 },
	{ "swap", FS_SWAPFS }, { "none", DT_FS_NONE },
};

/* The fstype that a filesystem needs. */
static int
fs_fstype(int kind)
{
	switch (kind) {
	case DT_FS_FFS1:
	case DT_FS_FFS2:
		return FS_BSDFFS;
	case DT_FS_FAT16:
	case DT_FS_FAT32:
		return FS_MSDOS;
	case DT_FS_EXT2:
		return FS_EXT2FS;
	case FS_SWAPFS:
		return FS_SWAP;
	default:
		return -1;
	}
}

/* Words. */

#define MAXWORDS	16

/* Splits a line into words; "key=a b" stays one word when it is quoted. */
static int
split(const char *line, char words[][128], int max, char *err, size_t esize)
{
	const char *p = line;
	int n = 0, q;
	size_t len;

	for (;;) {
		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '\0' || *p == '#' || *p == '\n')
			return n;
		if (n >= max)
			return fail(err, esize, "%s", "too many words");
		len = 0;
		q = 0;
		while (*p != '\0' && *p != '\n' && (q || (*p != ' ' &&
		    *p != '\t'))) {
			if (*p == '"')
				q = !q;
			if (len + 1 >= 128)
				return fail(err, esize, "%s", "a word is too long");
			words[n][len++] = *p++;
		}
		if (q)
			return fail(err, esize, "%s", "a quote is not closed");
		words[n][len] = '\0';
		n++;
	}
}

/* The value of "key=value", without quotes. */
static void
unquote(const char *v, char *out, size_t size)
{
	size_t len = 0;

	for (; *v != '\0' && len + 1 < size; v++)
		if (*v != '"')
			out[len++] = *v;
	out[len] = '\0';
}

static int
yesno(const char *v, int *out)
{
	if (strcmp(v, "yes") == 0)
		*out = 1;
	else if (strcmp(v, "no") == 0)
		*out = 0;
	else
		return -1;
	return 0;
}

/* A number of bytes, with K, M, G or T (1024-based): for ram=. */
static int
parse_bytes(const char *s, uint64_t *out)
{
	uint64_t v = 0, m;
	const char *p;

	for (p = s; isdigit((unsigned char)*p); p++) {
		if (v > (UINT64_MAX - 9) / 10)
			return -1;
		v = v * 10 + (uint64_t)(*p - '0');
	}
	if (p == s || p[0] == '\0' || p[1] != '\0')
		return -1;
	switch (*p) {
	case 'K': m = 1ULL << 10; break;
	case 'M': m = 1ULL << 20; break;
	case 'G': m = 1ULL << 30; break;
	case 'T': m = 1ULL << 40; break;
	default: return -1;
	}
	if (v == 0 || v > UINT64_MAX / m)
		return -1;
	*out = v * m;
	return 0;
}

/* The RAM of this machine (hw.physmem), for auto with no ram=. */
static uint64_t physmem_here;

void
dt_set_physmem(uint64_t n)
{
	physmem_here = n;
}

uint64_t
dt_physmem(void)
{
	return physmem_here;
}

static const struct {
	const char	*word;
	int		 kind;
	const char	*keys;		/* the keys it takes, " k1 k2 " */
} opnames[] = {
	{ "init", DT_OP_INIT, " " },
	{ "create", DT_OP_CREATE,
	    " size at fstype fs mount label type name active bootable " },
	{ "delete", DT_OP_DELETE, " " },
	{ "type", DT_OP_TYPE, " fstype type " },
	{ "flags", DT_OP_FLAGS, " active name bootable " },
	{ "mount", DT_OP_MOUNT, " path " },
	{ "format", DT_OP_FORMAT, " fs label " },
	{ "check", DT_OP_CHECK, " repair " },
	{ "resize", DT_OP_RESIZE, " size " },
	{ "gpt-fix-end", DT_OP_FIXEND, " " },
	{ "area", DT_OP_AREA, " start end " },
	{ "move", DT_OP_MOVE, " at " },
	{ "copy", DT_OP_COPY, " to at type " },
	{ "auto", DT_OP_AUTO, " ram fstab " },
	{ "installboot", DT_OP_INSTALLBOOT, " " },
	{ "softraid", DT_OP_SOFTRAID, " level with passfile " },
	{ "attach", DT_OP_ATTACH, " with passfile " },
	{ "detach", DT_OP_DETACH, " " },
	{ "relabel", DT_OP_RELABEL, " label " },
	{ "duid", DT_OP_DUID, " fstab " },
	{ "uuid", DT_OP_UUID, " " },
	{ "recover", DT_OP_RECOVER, " at size found type name " },
};

/* Operations on the whole disk: they name no partition. */
static int
no_target(int kind)
{
	return kind == DT_OP_FIXEND || kind == DT_OP_AREA ||
	    kind == DT_OP_AUTO || kind == DT_OP_INSTALLBOOT;
}

/* A partition: a letter a to p, or mbrN or gptN. */
static int
parse_target(const char *w, int *letter, int *entry, int *table)
{
	if (w[0] >= 'a' && w[0] <= 'p' && w[1] == '\0') {
		*letter = w[0];
		return 0;
	}
	if ((strncmp(w, "mbr", 3) == 0 || strncmp(w, "gpt", 3) == 0) &&
	    isdigit((unsigned char)w[3]) && strlen(w) <= 6 &&
	    strspn(w + 3, "0123456789") == strlen(w + 3)) {
		*table = w[0] == 'g' ? DT_TAB_GPT : DT_TAB_MBR;
		*entry = atoi(w + 3);
		return 0;
	}
	return -1;
}

/*
 * with=sd2:a,b: the other chunks of a softraid volume. A chunk with no
 * disk is on the disk of the queue.
 */
static int
parse_with(const char *val, struct dt_op *op, char *err, size_t esize)
{
	char buf[256], *item, *next, *colon;
	struct dt_chunkref *r;
	int entry = -1, table = 0;

	if (strlen(val) >= sizeof(buf))
		return fail(err, esize, "%s", "with= is too long");
	dt_strlcpy(buf, val, sizeof(buf));
	for (item = buf; item != NULL; item = next) {
		if ((next = strchr(item, ',')) != NULL)
			*next++ = '\0';
		if (op->nchunk > DT_SR_MAXWITH)
			return fail(err, esize, "with= takes %d chunks at most",
			    DT_SR_MAXWITH);
		r = &op->chunk[op->nchunk];
		memset(r, 0, sizeof(*r));
		if ((colon = strrchr(item, ':')) != NULL) {
			if (colon == item || (size_t)(colon - item) >=
			    sizeof(r->disk))
				return fail(err, esize, "with=: \"%s\" is not "
				    "DISK:PARTITION", item);
			memcpy(r->disk, item, (size_t)(colon - item));
			r->disk[colon - item] = '\0';
			item = colon + 1;
		}
		if (parse_target(item, &r->letter, &entry, &table) == -1 ||
		    r->letter == 0)
			return fail(err, esize, "with=: \"%s\" is not a "
			    "disklabel letter a to p: a softraid chunk is a "
			    "partition of fstype RAID", item);
		op->nchunk++;
	}
	return 0;
}

int
dt_op_parse(const char *line, struct dt_op *op, char *err, size_t esize)
{
	char words[MAXWORDS][128], key[32], val[128], look[40], *eq, *colon;
	char named[128] = "";
	size_t i, k;
	int n, w, first;

	memset(op, 0, sizeof(*op));
	op->entry = -1;
	op->fstype = -1;
	op->fs = -1;
	op->active = -1;
	op->bootable = -1;
	op->to_entry = -1;
	if ((n = split(line, words, MAXWORDS, err, esize)) == -1)
		return -1;
	if (n == 0)
		return 0;
	for (k = 0; k < sizeof(opnames) / sizeof(opnames[0]); k++)
		if (strcmp(words[0], opnames[k].word) == 0)
			break;
	if (k == sizeof(opnames) / sizeof(opnames[0]))
		return fail(err, esize, "unknown operation \"%s\"", words[0]);
	op->kind = opnames[k].kind;
	first = 2;
	if (no_target(op->kind)) {
		first = 1;
		if (n > 1 && strchr(words[1], '=') == NULL)
			return fail(err, esize, "%s is for the whole disk: it "
			    "takes no partition", words[0]);
	} else if (n < 2)
		return fail(err, esize, "%s needs a partition", words[0]);

	/* A copy from another disk names it: sd2:a. */
	if (op->kind == DT_OP_COPY && (colon = strrchr(words[1], ':')) !=
	    NULL) {
		if (colon == words[1] || (size_t)(colon - words[1]) >=
		    sizeof(op->from))
			return fail(err, esize, "\"%s\" is not DISK:PARTITION",
			    words[1]);
		memcpy(op->from, words[1], (size_t)(colon - words[1]));
		op->from[colon - words[1]] = '\0';
		dt_strlcpy(named, words[1], sizeof(named));
		memmove(words[1], colon + 1, strlen(colon + 1) + 1);
	}

	/* The target: a letter, mbrN, gptN; or for init, the table. */
	if (no_target(op->kind))
		;
	else if (op->kind == DT_OP_INIT) {
		if (strcmp(words[1], "gpt") == 0)
			op->table = DT_TAB_GPT;
		else if (strcmp(words[1], "mbr") == 0)
			op->table = DT_TAB_MBR;
		else if (strcmp(words[1], "none") == 0)
			op->table = DT_TAB_NONE;
		else
			return fail(err, esize, "%s", "init needs gpt, mbr or "
			    "none");
	} else if (op->kind == DT_OP_DUID) {
		if (strcmp(words[1], "new") == 0) {
			if (dt_new_duid(op->newduid, sizeof(op->newduid)) == -1)
				return fail(err, esize, "%s", "no new DUID: "
				    "every one that was tried is taken");
		} else if (strlen(words[1]) == 16 &&
		    strspn(words[1], "0123456789abcdefABCDEF") == 16) {
			for (i = 0; i < 16; i++)
				op->newduid[i] = (char)tolower(
				    (unsigned char)words[1][i]);
			op->newduid[16] = '\0';
		} else
			return fail(err, esize, "\"%s\" is not a DUID: give "
			    "new, or 16 hexadecimal digits", words[1]);
		/* The text has the DUID that Apply writes, not "new". */
		dt_strlcpy(named, op->newduid, sizeof(named));
	} else if (parse_target(words[1], &op->letter, &op->entry,
	    &op->table) == -1)
		return fail(err, esize, "\"%s\" is not a partition: give a "
		    "letter a to p, or mbrN or gptN", words[1]);

	/* uuid PART new: a new random one (Phase 12). */
	if (op->kind == DT_OP_UUID) {
		if (n < 3 || strcmp(words[2], "new") != 0)
			return fail(err, esize, "%s", "uuid needs new: uuid PART "
			    "new");
		first = 3;
	}
	for (w = first; w < n; w++) {
		if ((eq = strchr(words[w], '=')) == NULL ||
		    eq == words[w] || (size_t)(eq - words[w]) >= sizeof(key))
			return fail(err, esize, "\"%s\" is not key=value",
			    words[w]);
		memcpy(key, words[w], (size_t)(eq - words[w]));
		key[eq - words[w]] = '\0';
		unquote(eq + 1, val, sizeof(val));
		snprintf(look, sizeof(look), " %s ", key);
		if (strstr(opnames[k].keys, look) == NULL)
			return fail(err, esize, "%s does not take %s=",
			    words[0], key);
		if (strcmp(key, "size") == 0)
			dt_strlcpy(op->size, val, sizeof(op->size));
		else if (strcmp(key, "at") == 0)
			dt_strlcpy(op->at, val, sizeof(op->at));
		else if (strcmp(key, "to") == 0) {
			if (parse_target(val, &op->to_letter, &op->to_entry,
			    &op->to_table) == -1)
				return fail(err, esize, "to=%s is not a "
				    "partition: give a letter a to p, or mbrN or "
				    "gptN", val);
		}
		else if (strcmp(key, "start") == 0)
			dt_strlcpy(op->start, val, sizeof(op->start));
		else if (strcmp(key, "end") == 0)
			dt_strlcpy(op->end, val, sizeof(op->end));
		else if (strcmp(key, "fstype") == 0) {
			if ((op->fstype = dt_fstype_parse(val)) == -1)
				return fail(err, esize, "unknown fstype \"%s\"",
				    val);
		} else if (strcmp(key, "fs") == 0) {
			for (i = 0; i < sizeof(fsnames) / sizeof(fsnames[0]);
			    i++)
				if (strcmp(val, fsnames[i].name) == 0)
					op->fs = fsnames[i].kind;
			if (op->fs == -1)
				return fail(err, esize, "unknown fs \"%s\": "
				    "give ffs1, ffs2, fat16, fat32, ext2, "
				    "swap or none", val);
		} else if (strcmp(key, "mount") == 0 ||
		    strcmp(key, "path") == 0) {
			dt_strlcpy(op->mount, val, sizeof(op->mount));
			op->hasmount = 1;
		} else if (strcmp(key, "label") == 0) {
			dt_strlcpy(op->vlabel, val, sizeof(op->vlabel));
			op->hasvlabel = 1;
		} else if (strcmp(key, "type") == 0)
			dt_strlcpy(op->type, val, sizeof(op->type));
		else if (strcmp(key, "name") == 0) {
			dt_strlcpy(op->name, val, sizeof(op->name));
			op->hasname = 1;
		} else if (strcmp(key, "active") == 0) {
			if (yesno(val, &op->active) == -1)
				return fail(err, esize, "%s", "active= takes "
				    "yes or no");
		} else if (strcmp(key, "bootable") == 0) {
			if (yesno(val, &op->bootable) == -1)
				return fail(err, esize, "%s", "bootable= takes "
				    "yes or no");
		} else if (strcmp(key, "ram") == 0) {
			if (parse_bytes(val, &op->ram) == -1)
				return fail(err, esize, "ram=%s is not a size with a "
				    "unit: give 4G or 512M, for example", val);
		} else if (strcmp(key, "fstab") == 0 &&
		    op->kind == DT_OP_DUID) {
			if (yesno(val, &op->nofstab) == -1)
				return fail(err, esize, "%s", "fstab= takes yes "
				    "or no");
			op->nofstab = !op->nofstab;
		} else if (strcmp(key, "fstab") == 0) {
			if (val[0] != '/' || strlen(val) >= sizeof(op->fstabfile))
				return fail(err, esize, "fstab=%s is not a full path",
				    val);
			if (strcmp(val, "/etc/fstab") == 0)
				return fail(err, esize, "%s", "fstab= is for the fstab "
				    "of the new system: it cannot be /etc/fstab of "
				    "this one");
			dt_strlcpy(op->fstabfile, val, sizeof(op->fstabfile));
		} else if (strcmp(key, "repair") == 0) {
			if (yesno(val, &op->repair) == -1)
				return fail(err, esize, "%s", "repair= takes "
				    "yes or no");
		} else if (strcmp(key, "level") == 0) {
			if (strcmp(val, "raid1") == 0 || strcmp(val, "1") == 0)
				op->level = 1;
			else if (strcmp(val, "crypto") == 0 ||
			    strcmp(val, "C") == 0)
				op->level = 'C';
			else
				return fail(err, esize, "level=%s: give raid1 or "
				    "crypto", val);
		} else if (strcmp(key, "with") == 0) {
			if (op->nchunk == 0)
				op->nchunk = 1;
			if (parse_with(val, op, err, esize) == -1)
				return -1;
		} else if (strcmp(key, "found") == 0) {
			for (i = 0; i < sizeof(foundnames) /
			    sizeof(foundnames[0]); i++)
				if (strcmp(val, foundnames[i].name) == 0)
					op->found = foundnames[i].kind;
			if (op->found == DT_FS_NONE)
				return fail(err, esize, "found=%s: give ffs1, "
				    "ffs2, fat12, fat16, fat32, ext2, ext3, ext4 "
				    "or disklabel, as disktool find says", val);
		} else if (strcmp(key, "passfile") == 0) {
			if (val[0] != '/' || strlen(val) >= sizeof(op->passfile))
				return fail(err, esize, "passfile=%s is not a full "
				    "path", val);
			dt_strlcpy(op->passfile, val, sizeof(op->passfile));
		}
	}

	/* What each operation needs. */
	switch (op->kind) {
	case DT_OP_CREATE:
		if (op->size[0] == '\0')
			return fail(err, esize, "%s", "create needs size=");
		if (op->letter != 0 && (op->type[0] != '\0' || op->hasname ||
		    op->active != -1 || op->bootable != -1))
			return fail(err, esize, "%s", "type=, name=, active= "
			    "and bootable= are for MBR and GPT entries");
		if (op->entry >= 0 && (op->fstype != -1 || op->hasmount))
			return fail(err, esize, "%s", "fstype= and mount= are "
			    "for disklabel partitions");
		if (op->entry >= 0 && op->type[0] == '\0')
			return fail(err, esize, "%s", "create of an MBR or GPT "
			    "entry needs type=");
		break;
	case DT_OP_TYPE:
		if (op->letter != 0 && op->fstype == -1)
			return fail(err, esize, "%s", "type of a disklabel "
			    "partition needs fstype=");
		if (op->entry >= 0 && op->type[0] == '\0')
			return fail(err, esize, "%s", "type of an MBR or GPT "
			    "entry needs type=");
		break;
	case DT_OP_FLAGS:
		if (op->letter != 0)
			return fail(err, esize, "%s", "flags are for MBR and "
			    "GPT entries");
		if (op->active == -1 && !op->hasname && op->bootable == -1)
			return fail(err, esize, "%s", "flags needs active=, "
			    "name= or bootable=");
		break;
	case DT_OP_MOUNT:
		if (op->letter == 0)
			return fail(err, esize, "%s", "mount points are for "
			    "disklabel partitions");
		if (!op->hasmount)
			return fail(err, esize, "%s", "mount needs path=");
		break;
	case DT_OP_FORMAT:
		if (op->fs == -1)
			return fail(err, esize, "%s", "format needs fs=");
		break;
	case DT_OP_RESIZE:
		if (op->size[0] == '\0')
			return fail(err, esize, "%s", "resize needs size=");
		break;
	case DT_OP_RELABEL:
		if (!op->hasvlabel)
			return fail(err, esize, "%s", "relabel needs label= "
			    "(label=\"\" clears the label)");
		break;
	case DT_OP_RECOVER:
		if (op->at[0] == '\0' || op->size[0] == '\0' ||
		    op->found == DT_FS_NONE)
			return fail(err, esize, "%s", "recover needs at=, size= "
			    "and found=, as disktool find gives them");
		if (op->letter != 0 && (op->type[0] != '\0' || op->hasname))
			return fail(err, esize, "%s", "type= and name= are for "
			    "MBR and GPT entries");
		if (op->letter != 0 && op->found == DT_FS_LABEL_FOUND)
			return fail(err, esize, "%s", "a disklabel comes back "
			    "with its OpenBSD partition: give mbrN or gptN");
		if (op->entry >= 0 && (op->found == DT_FS_FFS1 ||
		    op->found == DT_FS_FFS2))
			return fail(err, esize, "%s", "an FFS goes in a "
			    "disklabel partition: give a letter a to p");
		break;
	case DT_OP_MOVE:
		if (op->at[0] == '\0')
			return fail(err, esize, "%s", "move needs at=, the new "
			    "start");
		break;
	case DT_OP_COPY:
		if (op->to_letter == 0 && op->to_entry < 0)
			return fail(err, esize, "%s", "copy needs to=, the new "
			    "partition");
		if (op->to_letter != 0 && op->type[0] != '\0')
			return fail(err, esize, "%s", "type= is for a copy to an "
			    "MBR or GPT entry");
		break;
	case DT_OP_AREA:
		if (op->start[0] == '\0' && op->end[0] == '\0')
			return fail(err, esize, "%s", "area needs start=, end= or "
			    "both");
		break;
	case DT_OP_SOFTRAID:
	case DT_OP_ATTACH:
	case DT_OP_DETACH:
		if (op->letter == 0)
			return fail(err, esize, "%s needs a disklabel letter: a "
			    "softraid chunk is a partition of fstype RAID",
			    words[0]);
		if (op->kind == DT_OP_SOFTRAID && op->level == 0)
			return fail(err, esize, "%s", "softraid needs level=raid1 "
			    "or level=crypto");
		if (op->nchunk == 0)
			op->nchunk = 1;
		op->chunk[0].letter = op->letter;
		break;
	default:
		break;
	}

	/* The text: the words, one blank between them. */
	for (w = 0; w < n; w++) {
		if (w > 0)
			strlcat(op->text, " ", sizeof(op->text));
		strlcat(op->text, w == 1 && named[0] != '\0' ? named : words[w],
		    sizeof(op->text));
	}
	return 1;
}

/* Sizes. */

/* 1 MiB in sectors: where new partitions start. */
static uint64_t
align(const struct dt_disk *d)
{
	uint64_t a = (1024 * 1024) / d->secsize;

	return a > 0 ? a : 1;
}

/*
 * A size or a place: a number of sectors, or a number with K, M, G or T
 * (bytes, in units of 1024); for a size also "N%" of avail and "rest".
 */
static int
parse_amount(const char *s, const struct dt_disk *d, uint64_t avail, int size,
    uint64_t *out, char *err, size_t esize)
{
	char *end;
	double v, mul = 0;
	unsigned long long n;

	if (size && strcmp(s, "rest") == 0) {
		*out = avail;
		return 0;
	}
	if (*s == '\0' || *s == '-' || !isdigit((unsigned char)*s))
		return fail(err, esize, "\"%s\" is not a %s", s,
		    size ? "size" : "sector number");
	v = strtod(s, &end);
	if (size && strcmp(end, "%") == 0) {
		if (v <= 0 || v > 100)
			return fail(err, esize, "%s is not 1%% to 100%%", s);
		*out = (uint64_t)((double)avail * v / 100);
		return 0;
	}
	switch (*end) {
	case '\0':
		n = strtoull(s, &end, 10);
		if (*end != '\0')
			return fail(err, esize, "\"%s\": sectors are whole "
			    "numbers", s);
		*out = n;
		return 0;
	case 'k': case 'K': mul = 1024.0; break;
	case 'm': case 'M': mul = 1024.0 * 1024; break;
	case 'g': case 'G': mul = 1024.0 * 1024 * 1024; break;
	case 't': case 'T': mul = 1024.0 * 1024 * 1024 * 1024; break;
	default:
		break;
	}
	if (mul == 0 || end[1] != '\0')
		return fail(err, esize, "\"%s\": the units are K, M, G and T, "
		    "or none for sectors", s);
	*out = (uint64_t)(v * mul / d->secsize);
	return 0;
}

/*
 * Finds the place of a new partition in the free spaces fr[]. With at=,
 * the partition starts there; with no at=, it starts on the first 1 MiB
 * boundary of the first free space where it fits, and after the sector
 * avoid when that is in the free space (the disklabel, for ext2 and FAT).
 */
static int
place(const struct dt_disk *d, const struct dt_free *fr, int nfr,
    const struct dt_op *op, uint64_t avoid, uint64_t *off, uint64_t *len,
    char *err, size_t esize)
{
	uint64_t at, avail, start, end, a = align(d), most = 0;
	char hs[16], hm[16];
	int i;

	if (op->at[0] != '\0') {
		if (parse_amount(op->at, d, 0, 0, &at, err, esize) == -1)
			return -1;
		for (i = 0; i < nfr; i++)
			if (at >= fr[i].start && at < fr[i].start + fr[i].size)
				break;
		if (i == nfr)
			return fail(err, esize, "sector %llu is not in free "
			    "space", (unsigned long long)at);
		avail = fr[i].start + fr[i].size - at;
		if (parse_amount(op->size, d, avail, 1, len, err, esize) == -1)
			return -1;
		if (*len == 0)
			return fail(err, esize, "%s", "the size is less than "
			    "one sector");
		if (*len > avail) {
			dt_human(avail * d->secsize, hm, sizeof(hm));
			return fail(err, esize, "%s does not fit: from sector "
			    "%llu there is %s", op->size,
			    (unsigned long long)at, hm);
		}
		*off = at;
		return 0;
	}
	for (i = 0; i < nfr; i++) {
		end = fr[i].start + fr[i].size;
		start = (fr[i].start + a - 1) / a * a;
		if (avoid >= start && avoid < end)
			start = (avoid + a) / a * a;
		if (start >= end)
			continue;
		avail = end - start;
		if (avail > most)
			most = avail;
		if (parse_amount(op->size, d, avail, 1, len, err, esize) == -1)
			return -1;
		if (*len > 0 && *len <= avail) {
			*off = start;
			return 0;
		}
	}
	if (most == 0)
		return fail(err, esize, "%s", "there is no free space");
	dt_human(most * d->secsize, hm, sizeof(hm));
	if (parse_amount(op->size, d, most, 1, len, err, esize) == 0 &&
	    *len == 0)
		return fail(err, esize, "%s", "the size is less than one "
		    "sector");
	dt_human(*len * d->secsize, hs, sizeof(hs));
	return fail(err, esize, "no free space of %s: the largest is %s", hs,
	    hm);
}

/* Targets. */

static struct dt_part *
find_part(struct dt_disk *d, int letter)
{
	int i = letter - 'a';

	if (!d->haslabel || i < 0 || i >= d->npart || d->part[i].letter == 0)
		return NULL;
	return &d->part[i];
}

static int
find_outer(const struct dt_disk *d, int entry)
{
	int i;

	for (i = 0; i < d->nouter; i++)
		if (d->outer[i].index == entry)
			return i;
	return -1;
}

static int
get_part(struct dt_disk *d, const struct dt_op *op, struct dt_part **p,
    char *err, size_t esize)
{
	if ((*p = find_part(d, op->letter)) == NULL)
		return fail(err, esize, "there is no partition %c",
		    op->letter);
	if ((*p)->letter == 'c' && op->kind != DT_OP_MOUNT &&
	    op->kind != DT_OP_CHECK)
		return fail(err, esize, "%s", "c is the whole disk: it cannot "
		    "be changed");
	return 0;
}

static int
get_outer(struct dt_disk *d, const struct dt_op *op, int *i, char *err,
    size_t esize)
{
	const char *why;

	if (d->table == DT_TAB_NONE)
		return fail(err, esize, "%s", "the disk has no partition "
		    "table");
	if (d->table != op->table)
		return fail(err, esize, "the disk has %s %s: name its "
		    "entries %s0, %s1 and so on",
		    d->table == DT_TAB_GPT ? "a" : "an", what(d->table),
		    d->table == DT_TAB_GPT ? "gpt" : "mbr",
		    d->table == DT_TAB_GPT ? "gpt" : "mbr");
	if (op->kind == DT_OP_CREATE)
		return 0;
	if ((*i = find_outer(d, op->entry)) == -1)
		return fail(err, esize, "there is no %s entry %d",
		    what(d->table), op->entry);
	if (d->outer[*i].extended && !dt_logical(d, *i) &&
	    op->kind != DT_OP_FLAGS && op->kind != DT_OP_DELETE)
		return fail(err, esize, "MBR entry %d is the extended entry, "
		    "which holds the logical entries: disktool deletes it when "
		    "it is empty, and changes only active= of it",
		    d->outer[*i].index);
	if ((dt_logical(d, *i) || d->outer[*i].extended) &&
	    (op->kind == DT_OP_DELETE || op->kind == DT_OP_TYPE ||
	    op->kind == DT_OP_RESIZE || op->kind == DT_OP_MOVE) &&
	    (why = dt_logical_bad(d)) != NULL)
		return fail(err, esize, "disktool does not change this chain "
		    "of logical entries: %s", why);
	return 0;
}

/*
 * newfs, fsck and the other tools need a device for logical slot i. With
 * no disklabel on the disk, the kernel shows only the first logical
 * entry as a letter: spoofmbr() in subr_disk.c adds the start of the
 * extended entry twice when it follows the chain (spike E0).
 */
static int
logical_device(const struct dt_disk *d, int i, char *err, size_t esize)
{
	int idx[DT_MAXOUTER];

	if (!dt_logical(d, i) || d->haslabel)
		return 0;
	if (dt_logical_order(d, idx, DT_MAXOUTER) > 0 && idx[0] == i)
		return 0;
	return fail(err, esize, "the kernel shows no letter for MBR entry %d, "
	    "and the tools need one: with no disklabel on the disk, OpenBSD "
	    "shows only the first logical entry as a letter",
	    d->outer[i].index);
}

/* The free spaces outside the extended entry (0), or inside it (1). */
static int
frees(const struct dt_disk *d, int logical, struct dt_free *fr)
{
	int i, n = 0;

	for (i = 0; i < d->nofree; i++)
		if (d->ofree[i].logical == logical)
			fr[n++] = d->ofree[i];
	return n;
}

/* Why p may not be changed, or NULL. */
static const char *
in_use(const struct dt_part *p, int strict)
{
	if (p->use & DT_USE_MOUNTED)
		return "is mounted";
	if (p->use & DT_USE_SWAP)
		return "is swap in use";
	if (p->use & DT_USE_RAID)
		return "is a softraid chunk";
	if (p->plan & DT_PLAN_SOFTRAID)
		return "is a chunk of a new softraid volume in this queue";
	if (strict && (p->issues & DT_ISS_INUSE))
		return "lies on data in use";
	if (strict && (p->issues & DT_ISS_ONC))
		return "lies on the filesystem on c";
	return NULL;
}

/* The letter of outer entry i, if the label holds one, and its use. */
static struct dt_part *
outer_letter(struct dt_disk *d, int i)
{
	int k;

	for (k = 0; k < d->npart; k++)
		if (d->part[k].letter != 0 && d->part[k].origin ==
		    DT_FROM_OUTER && d->part[k].outer == i)
			return &d->part[k];
	return NULL;
}

static int
outer_free(struct dt_disk *d, int i, const char *doing, char *err,
    size_t esize)
{
	struct dt_part *p = outer_letter(d, i);
	const char *why;

	if (p != NULL && (why = in_use(p, 0)) != NULL)
		return fail(err, esize, "cannot %s %s %d: its letter %c %s",
		    doing, what(d->table), d->outer[i].index, p->letter, why);
	return 0;
}

static int
parse_type(const struct dt_disk *d, const char *s, uint8_t *mbr, char *guid,
    size_t gsize, int *openbsd, char *err, size_t esize)
{
	unsigned long v;
	char *end;
	size_t i;

	*openbsd = 0;
	if (strcmp(s, "extended") == 0) {
		if (d->table != DT_TAB_MBR)
			return fail(err, esize, "%s", "extended entries are for "
			    "an MBR");
		*mbr = 0x0f;
		guid[0] = '\0';
		return 0;
	}
	for (i = 0; i < NTYPES; i++)
		if (strcmp(s, types[i].name) == 0) {
			*mbr = types[i].mbr;
			dt_strlcpy(guid, types[i].guid, gsize);
			*openbsd = i == 0;
			return 0;
		}
	if (d->table == DT_TAB_MBR) {
		v = strtoul(s, &end, 16);
		if (*s == '\0' || *end != '\0' || strlen(s) > 2 || v == 0)
			return fail(err, esize, "unknown MBR type \"%s\": give "
			    "a name (openbsd, efi, msdata, linux, swap) or "
			    "two hex digits", s);
		if (v == 0xee)
			return fail(err, esize, "%s", "type EE is for the "
			    "protective MBR of a GPT disk");
		*mbr = (uint8_t)v;
		*openbsd = v == 0xa6;
		return 0;
	}
	if (strlen(s) != 36 || s[8] != '-' || s[13] != '-' || s[18] != '-' ||
	    s[23] != '-' || strspn(s, "0123456789abcdefABCDEF-") != 36)
		return fail(err, esize, "unknown GPT type \"%s\": give a name "
		    "(openbsd, efi, msdata, linux, swap) or a GUID", s);
	for (i = 0; i < 36 && i + 1 < gsize; i++)
		guid[i] = (char)toupper((unsigned char)s[i]);
	guid[i] = '\0';
	*openbsd = strcmp(guid, types[0].guid) == 0;
	return 0;
}

/* The type of outer entry i as type= takes it: a name, two hex digits or
 * a GUID. */
static void
type_word(int table, const char *guid, uint8_t mbr, char *buf, size_t size)
{
	size_t k;

	for (k = 0; k < NTYPES; k++)
		if (table == DT_TAB_GPT ? strcmp(guid, types[k].guid) == 0 :
		    mbr == types[k].mbr) {
			snprintf(buf, size, "%s", types[k].name);
			return;
		}
	if (table == DT_TAB_GPT)
		snprintf(buf, size, "%s", guid);
	else
		snprintf(buf, size, "%02x", mbr);
}

void
dt_outer_typearg(const struct dt_disk *d, int i, char *buf, size_t size)
{
	type_word(d->table, d->outer[i].type, d->outer[i].mbrtype, buf, size);
}

static int
check_name(const char *name, char *err, size_t esize)
{
	const char *s;

	if (strlen(name) > 36)
		return fail(err, esize, "%s", "a GPT name has 36 characters "
		    "at most");
	for (s = name; *s != '\0'; s++)
		if (*s < 0x20 || *s > 0x7e)
			return fail(err, esize, "%s", "a GPT name takes plain "
			    "ASCII characters only");
	return 0;
}

static int
check_vlabel(int kind, const char *v, char *err, size_t esize)
{
	const char *s;

	for (s = v; *s != '\0'; s++)
		if (*s < 0x20 || *s > 0x7e)
			return fail(err, esize, "%s", "a label takes plain ASCII "
			    "characters only");
	if (kind == DT_FS_FAT12 || kind == DT_FS_FAT16 ||
	    kind == DT_FS_FAT32) {
		if (strlen(v) > 11)
			return fail(err, esize, "%s", "a FAT label has 11 "
			    "characters at most");
	} else if (kind == DT_FS_EXT2) {
		if (strlen(v) > 16)
			return fail(err, esize, "%s", "an ext2 label has "
			    "16 characters at most");
	} else
		return fail(err, esize, "%s", "only FAT and ext2 take a "
		    "label");
	return 0;
}

static int
check_mount(const char *m, char *err, size_t esize)
{
	if (strcmp(m, "none") == 0)
		return 0;
	if (m[0] != '/' || strpbrk(m, " \t#") != NULL)
		return fail(err, esize, "%s", "a mount point is a path from "
		    "/, with no blanks, or none");
	return 0;
}

/*
 * FAT: the sectors in a cluster that newfs_msdos is given (-c). Its own
 * choice can give too few clusters for FAT16 (Apply tests), and a FAT32
 * at 3072 MB that fsck_msdos rejects (spike S1). FAT16 takes the smallest
 * cluster that keeps 65524 clusters or fewer; FAT32 the cluster size of
 * the usual table, smaller when there would be too few clusters. A size
 * where no cluster size gives a valid FAT is refused.
 */
/*
 * The smallest FAT, in sectors, that has room for every cluster of a
 * filesystem of total sectors with spc sectors a cluster, as newfs_msdos
 * lays it out by default (2 FATs; FAT16: 1 reserved sector and 512 root
 * entries; FAT32: 32 reserved sectors); 0 if none fits. newfs_msdos's own
 * choice can be a cluster or two short, and fsck_msdos then fails: Apply
 * gives it this size with -a.
 */
static uint64_t
fat_sectors(int kind, uint64_t total, uint32_t bps, uint64_t spc,
    uint64_t *data)
{
	uint64_t rsv, rde, e, f;

	rsv = kind == DT_FS_FAT32 ? 32 : 1;
	rde = kind == DT_FS_FAT32 ? 0 : (512 * 32 + bps - 1) / bps;
	e = kind == DT_FS_FAT32 ? 4 : 2;
	if (total <= rsv + rde)
		return 0;
	*data = total - rsv - rde;
	/* Room for every sector as a cluster; then as small as it can be. */
	f = ((*data / spc + 2) * e + bps - 1) / bps;
	while (f > 1 && 2 * (f - 1) < *data &&
	    (*data - 2 * (f - 1)) / spc + 2 <= (f - 1) * bps / e)
		f--;
	return 2 * f < *data ? f : 0;
}

static uint64_t
fat_clusters(int kind, uint64_t total, uint32_t bps, uint64_t spc)
{
	uint64_t data = 0, f = fat_sectors(kind, total, bps, spc, &data);

	return f == 0 ? 0 : (data - 2 * f) / spc;
}

uint32_t
dt_fat_size(int kind, uint64_t nsect, uint32_t secsize, int spc)
{
	uint64_t data = 0;

	return (uint32_t)fat_sectors(kind, nsect, secsize, spc, &data);
}

#define FAT_MARGIN	16	/* clusters: newfs_msdos counts a little
				   differently */

/*
 * The first size in MB (from 1 to 65536) whose cluster count, at spc
 * sectors a cluster, is at least min (up) or more than max (not up).
 */
static uint64_t
fat_mb(int kind, uint32_t bps, uint64_t spc, uint64_t lim, int up)
{
	uint64_t mb, cl;

	for (mb = 1; mb <= 65536; mb++) {
		cl = fat_clusters(kind, (mb << 20) / bps, bps, spc);
		if (up ? cl >= lim : cl > lim)
			return mb;
	}
	return mb;
}

int
dt_fat_spc(int kind, uint64_t nsect, uint32_t secsize, char *err,
    size_t esize)
{
	uint64_t spc, cl, bytes = nsect * secsize, cb;

	if (kind == DT_FS_FAT16) {
		for (spc = 1; spc * secsize <= 32768; spc *= 2) {
			cl = fat_clusters(kind, nsect, secsize, spc);
			if (cl < 4085 + FAT_MARGIN)
				return fail(err, esize, "too small for FAT16: "
				    "give %lluM or more",
				    (unsigned long long)fat_mb(kind, secsize,
				    1, 4085 + FAT_MARGIN, 1));
			if (cl <= 65524 - FAT_MARGIN)
				return (int)spc;
		}
		return fail(err, esize, "too large for FAT16 (%lluM at most): "
		    "use fs=fat32", (unsigned long long)fat_mb(kind, secsize,
		    spc / 2, 65524 - FAT_MARGIN, 0) - 1);
	}
	if (bytes <= 260ULL << 20)
		cb = 512;
	else if (bytes <= 8ULL << 30)
		cb = 4096;
	else if (bytes <= 16ULL << 30)
		cb = 8192;
	else if (bytes <= 32ULL << 30)
		cb = 16384;
	else
		cb = 32768;
	spc = cb > secsize ? cb / secsize : 1;
	for (;;) {
		cl = fat_clusters(kind, nsect, secsize, spc);
		if (cl >= 65525 + FAT_MARGIN || spc == 1)
			break;
		spc /= 2;
	}
	if (cl < 65525 + FAT_MARGIN)
		return fail(err, esize, "too small for FAT32: give %lluM or "
		    "more, or use fs=fat16", (unsigned long long)fat_mb(kind,
		    secsize, 1, 65525 + FAT_MARGIN, 1));
	if (cl > 0x0ffffff5ULL)
		return fail(err, esize, "%s", "too large for FAT32");
	return (int)spc;
}

static int
check_fat(int kind, uint64_t nsect, uint32_t secsize, char *err,
    size_t esize)
{
	if (kind != DT_FS_FAT16 && kind != DT_FS_FAT32)
		return 0;
	return dt_fat_spc(kind, nsect, secsize, err, esize) == -1 ? -1 : 0;
}

/*
 * The fstype that the kernel gives an MBR or GPT entry when it shows it
 * as a letter (when the disk has no label), or 0 for none.
 */
static int
outer_fstype(const struct dt_disk *d, const struct dt_outer *o)
{
	static const uint8_t fat[] = { 0x01, 0x04, 0x06, 0x0b, 0x0c, 0x0e,
	    0xef };
	size_t i;

	if (o->openbsd || o->extended || o->size == 0)
		return 0;
	if (d->table == DT_TAB_GPT) {
		if (strcmp(o->type, types[1].guid) == 0 ||
		    strcmp(o->type, types[2].guid) == 0)
			return FS_MSDOS;
		if (strcmp(o->type, types[3].guid) == 0)
			return FS_EXT2FS;
		return 0;
	}
	for (i = 0; i < sizeof(fat); i++)
		if (o->mbrtype == fat[i])
			return FS_MSDOS;
	if (o->mbrtype == 0x83)
		return FS_EXT2FS;
	if (o->mbrtype == 0x07)
		return FS_NTFS;
	return 0;
}

/*
 * Does newfs_ext2fs need -I for entry slot? It refuses a letter whose
 * fstype is not ext2fs, and the letter that the kernel makes for an entry
 * follows the type of the entry (an ext2 in a "Microsoft data" entry).
 */
int
dt_ext2_any_fstype(const struct dt_disk *d, int slot)
{
	int k;

	for (k = 0; k < d->npart; k++)
		if (d->part[k].letter != 0 && d->part[k].origin ==
		    DT_FROM_OUTER && d->part[k].outer == slot)
			return d->part[k].fstype != FS_EXT2FS;
	return outer_fstype(d, &d->outer[slot]) != FS_EXT2FS;
}

/* Puts outer entry i in the label as letter, with fstype. */
static int
add_letter(struct dt_disk *d, int i, int fstype)
{
	static const char order[] = "ijklmnopdefghab";
	struct dt_part *p;
	const char *c;
	int k;

	for (c = order; *c != '\0'; c++) {
		k = *c - 'a';
		if (d->part[k].letter == 0)
			break;
	}
	if (*c == '\0')
		return 0;
	p = &d->part[k];
	memset(p, 0, sizeof(*p));
	p->letter = *c;
	p->off = d->outer[i].start;
	p->size = d->outer[i].size;
	p->fstype = (uint8_t)fstype;
	p->outer = i;
	p->origin = DT_FROM_OUTER;
	if (k >= d->npart)
		d->npart = k + 1;
	return *c;
}

/*
 * A format or check of an entry needs a device. With no label, the kernel
 * shows the entry as a letter; in a label, the entry needs a letter of
 * its own (spike W0), which this adds.
 */
static void
give_letter(struct dt_disk *d, int i, int kind, struct dt_op *op)
{
	if (!d->haslabel || outer_letter(d, i) != NULL)
		return;
	op->added = add_letter(d, i, kind == DT_FS_EXT2 ? FS_EXT2FS :
	    FS_MSDOS);
	if (op->added != 0)
		d->part[op->added - 'a'].plan = DT_PLAN_NEW;
}

/* Operations. */

/*
 * A recovered OpenBSD entry: its disklabel is on the disk, and the model
 * shows it after Apply. A new one now would write over it.
 */
static int
label_waits(const struct dt_disk *d, char *err, size_t esize)
{
	if (!d->labelback)
		return 0;
	return fail(err, esize, "%s", "the disklabel of the recovered "
	    "OpenBSD partition shows after Apply: apply the queue first");
}

/*
 * A new label, as disklabel(8) makes one: the entries that the kernel
 * shows as letters (from i on) are kept in it.
 */
static void
new_label(struct dt_disk *d, uint64_t start, uint64_t end)
{
	int i, k, idx[DT_MAXOUTER], n = 0, t;

	memset(d->part, 0, sizeof(d->part));
	d->haslabel = 1;
	d->newlabel = 1;
	d->duid[0] = '\0';
	d->typename[0] = d->packname[0] = '\0';
	d->bstart = start;
	d->bend = end;
	d->labelsect = start + DOS_LABELSECTOR;
	d->npart = DT_MAXPART;
	d->part['c' - 'a'].letter = 'c';
	d->part['c' - 'a'].size = d->nsect;
	d->part['c' - 'a'].outer = -1;
	for (i = 0; i < d->nouter; i++) {
		for (k = n; k > 0 && d->outer[idx[k - 1]].index >
		    d->outer[i].index; k--)
			idx[k] = idx[k - 1];
		idx[k] = i;
		n++;
	}
	for (k = 0, t = 'i'; k < n && t <= 'p'; k++) {
		i = idx[k];
		if (outer_fstype(d, &d->outer[i]) == 0)
			continue;
		if (add_letter(d, i, outer_fstype(d, &d->outer[i])) != 0)
			t++;
	}
	dt_disk_check(d);
}

/*
 * The automatic layout (auto.c) over the whole OpenBSD area, as
 * disklabel -A gives it: for the RAM of ram=, or of this machine. Each FFS
 * letter gets a new FFS2. The mount points are for the system that will
 * run from this disk: Apply does not put them in this system's fstab.
 */
static int
op_auto(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part made[DT_MAXPART], *p;
	char own[DT_MAXPART + 1], hs[16];
	int i, k, n = 0, nm = 0, table = 0;

	if (label_waits(d, err, esize) == -1)
		return -1;
	if (!d->haslabel) {
		if (d->obsd >= 0)
			new_label(d, d->outer[d->obsd].start,
			    d->outer[d->obsd].start + d->outer[d->obsd].size);
		else if (d->table == DT_TAB_NONE)
			new_label(d, 0, d->nsect);
		else
			return fail(err, esize, "the %s has no OpenBSD "
			    "partition: make one first (type=openbsd)",
			    what(d->table));
	}
	for (k = 0; k < d->npart; k++) {
		p = &d->part[k];
		if (p->letter != 0 && p->letter != 'c' &&
		    p->origin != DT_FROM_OUTER)
			own[n++] = (char)p->letter;
	}
	own[n] = '\0';
	if (n > 0)
		return fail(err, esize, "auto fills the whole OpenBSD area: "
		    "delete %s first", own);
	p = &d->part['c' - 'a'];
	if (p->use != 0 || p->fs.kind != DT_FS_NONE)
		return fail(err, esize, "c %s: the automatic layout would "
		    "write over it", p->use != 0 ? "is in use" :
		    "holds a filesystem");
	op->ramused = op->ram != 0 ? op->ram : physmem_here;
	if (dt_auto_layout(d, op->ramused, made, &nm, &table) == -1 ||
	    nm == 0) {
		dt_human((d->bend - d->bstart) * d->secsize, hs, sizeof(hs));
		return fail(err, esize, "the OpenBSD area (%s) is too small for "
		    "the automatic layout: it needs 1M at least", hs);
	}
	for (i = 0; i < nm; i++) {
		k = made[i].letter - 'a';
		p = &d->part[k];
		*p = made[i];
		p->origin = DT_OWN;
		p->plan = DT_PLAN_NEW;
		if (p->fstype == FS_BSDFFS) {
			p->plan |= DT_PLAN_FORMAT;
			p->planfs = DT_FS_FFS2;
			p->fs.kind = DT_FS_FFS2;
		}
		if (k >= d->npart)
			d->npart = k + 1;
		op->autoletters[i] = (char)made[i].letter;
	}
	op->autoletters[nm] = '\0';
	op->layout = table;
	return 0;
}

/*
 * The EFI system partition that installboot(8) uses on a GPT disk: the
 * entry of that type with the lowest index. -1: none.
 */
int
dt_boot_entry(const struct dt_disk *d)
{
	int i, best = -1;

	if (d->table != DT_TAB_GPT)
		return -1;
	for (i = 0; i < d->nouter; i++)
		if (strcasecmp(d->outer[i].type, types[1].guid) == 0 &&
		    (best == -1 || d->outer[i].index < d->outer[best].index))
			best = i;
	return best;
}

/*
 * installboot(8), as on amd64. GPT: the EFI boot programs go in the EFI
 * system partition, which needs FAT and a letter. MBR: biosboot goes in
 * the first sector of the OpenBSD partition and boot in the root folder
 * of a, which needs FFS and is mounted for it; the MBR boot code starts
 * the active entry. No table: installboot would write biosboot in sector
 * 0, where fdisk(8) and disktool then read its code as MBR entries; so
 * disktool asks for an MBR.
 */
static int
op_installboot(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p;
	int i, kind;

	if (!d->haslabel)
		return fail(err, esize, "%s", "installboot needs a disklabel: "
		    "make the partitions first");
	if (d->table == DT_TAB_GPT) {
		if ((i = dt_boot_entry(d)) == -1)
			return fail(err, esize, "%s", "installboot on a GPT disk "
			    "needs an EFI system partition: create gptN "
			    "type=efi size=260M fs=fat32");
		kind = d->outerfs[i].kind;
		if (kind != DT_FS_FAT12 && kind != DT_FS_FAT16 &&
		    kind != DT_FS_FAT32)
			return fail(err, esize, "GPT entry %d, the EFI system "
			    "partition, has no FAT filesystem: format gpt%d "
			    "fs=fat32", d->outer[i].index, d->outer[i].index);
		if ((p = outer_letter(d, i)) == NULL)
			return fail(err, esize, "GPT entry %d has no letter in "
			    "the disklabel: installboot finds the EFI system "
			    "partition by its letter", d->outer[i].index);
		if (p->use != 0)
			return fail(err, esize, "%c, the EFI system partition, is "
			    "in use: installboot mounts it", p->letter);
		op->slot = i;
	} else {
		if (d->table != DT_TAB_MBR)
			return fail(err, esize, "%s", "installboot needs an MBR or "
			    "a GPT: with no table, biosboot goes in sector 0, "
			    "and other programs read it as an MBR (queue init "
			    "mbr on a blank disk)");
		if (d->obsd < 0)
			return fail(err, esize, "%s", "installboot needs the "
			    "OpenBSD entry of the MBR: biosboot goes in its first "
			    "sector");
		if (!d->outer[d->obsd].active)
			return fail(err, esize, "the OpenBSD entry (mbr%d) is not "
			    "active, and the MBR boot code starts the active "
			    "entry: queue flags mbr%d active=yes first",
			    d->outer[d->obsd].index, d->outer[d->obsd].index);
		p = find_part(d, 'a');
		if (p == NULL || p->fstype != FS_BSDFFS ||
		    (p->fs.kind != DT_FS_FFS1 && p->fs.kind != DT_FS_FFS2))
			return fail(err, esize, "%s", "installboot needs a with "
			    "FFS: the boot program goes in its root folder");
		if (p->use != 0)
			return fail(err, esize, "%s", "a is in use: Apply mounts a "
			    "to install the boot program (for the disk of this "
			    "system, run installboot(8) itself)");
		op->slot = 'a' - 'a';
	}
	d->planboot = 1;
	return 0;
}

/* Can a filesystem at mount point mp hold setuid programs? (install.sub) */
static int
suid_ok(const char *mp)
{
	static const char *const ok[] = {
		"/sbin", "/usr", "/usr/bin", "/usr/sbin", "/usr/libexec",
		"/usr/local", "/usr/X11R6", "/usr/X11R6/bin"
	};
	size_t i;

	for (i = 0; i < sizeof(ok) / sizeof(ok[0]); i++)
		if (strcmp(mp, ok[i]) == 0)
			return 1;
	return strncmp(mp, "/usr/libexec/", 13) == 0 ||
	    strncmp(mp, "/usr/local/", 11) == 0;
}

/* Is mp, or a folder above it, the filesystem that holds path? */
static size_t
holds(const char *mp, const char *path)
{
	size_t n = strlen(mp);

	if (strcmp(mp, "/") == 0)
		return 1;
	if (strncmp(path, mp, n) == 0 && (path[n] == '\0' || path[n] == '/'))
		return n;
	return 0;
}

static int
mp_cmp(const char *a, const char *b)
{
	char x[104], y[104];

	/* As the installer sorts "MP!DEV": "/usr!" comes before "/usr/". */
	snprintf(x, sizeof(x), "%s!", a);
	snprintf(y, sizeof(y), "%s!", b);
	return strcmp(x, y);
}

/*
 * The fstab of the system on the letters of auto op, as the installer
 * writes it: swap first, then the mount points in order; / is "rw 1 1",
 * the others nodev and, where no setuid program belongs, nosuid; the
 * filesystem of /usr/local gets wxallowed. duid names the disk.
 */
int
dt_auto_fstab(const struct dt_disk *d, const struct dt_op *op,
    const char *duid, char *buf, size_t size)
{
	const struct dt_part *p, *ffs[DT_MAXPART];
	const char *wx = NULL;
	size_t len = 0, best = 0, h;
	int i, k, n = 0, root;

	buf[0] = '\0';
	for (i = 0; op->autoletters[i] != '\0'; i++) {
		p = &d->part[op->autoletters[i] - 'a'];
		if (p->fstype == FS_SWAP && len < size)
			len += (size_t)snprintf(buf + len, size - len,
			    "%s.%c none swap sw\n", duid, p->letter);
		if (p->fstype != FS_BSDFFS || p->mount[0] == '\0')
			continue;
		for (k = n; k > 0 && mp_cmp(ffs[k - 1]->mount, p->mount) > 0;
		    k--)
			ffs[k] = ffs[k - 1];
		ffs[k] = p;
		n++;
		if ((h = holds(p->mount, "/usr/local")) > best) {
			best = h;
			wx = p->mount;
		}
	}
	for (k = 0; k < n && len < size; k++) {
		p = ffs[k];
		root = strcmp(p->mount, "/") == 0;
		len += (size_t)snprintf(buf + len, size - len,
		    "%s.%c %s ffs rw%s%s%s %s\n", duid, p->letter, p->mount,
		    p->mount == wx ? ",wxallowed" : "", root ? "" : ",nodev",
		    root || suid_ok(p->mount) ? "" : ",nosuid",
		    root ? "1 1" : "1 2");
	}
	return len < size ? 0 : -1;
}

static int
op_init(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	uint64_t ent = 16384 / d->secsize;

	/* init none takes away a table with no entries (D27). */
	if (op->table == DT_TAB_NONE) {
		if (d->table == DT_TAB_NONE)
			return fail(err, esize, "%s", "the disk has no table");
		if (d->nouter != 0)
			return fail(err, esize, "the %s has entries: delete them "
			    "first", what(d->table));
		if (d->haslabel)
			return fail(err, esize, "%s", "the disk has a disklabel: "
			    "init none takes only a table with nothing in it");
		d->table = DT_TAB_NONE;
		d->newtable = 0;
		d->obsd = -1;
		d->bstart = 0;
		d->bend = d->nsect;
		/* With no table, the disklabel is in sector 1, as on a blank disk. */
		d->labelsect = DOS_LABELSECTOR;
		return 0;
	}
	/* A table with no entries is blank too: a used disk, emptied. */
	if (d->haslabel || d->nouter != 0)
		return fail(err, esize, "%s", "init needs a blank disk, or an "
		    "MBR or GPT with no entries: delete the entries first");
	d->table = op->table;
	d->newtable = 1;
	d->obsd = -1;
	if (op->table == DT_TAB_GPT) {
		if (d->nsect < 2 * (ent + 2) + align(d))
			return fail(err, esize, "%s", "the disk is too small "
			    "for a GPT");
		d->gpt_first = 2 + ent;
		d->gpt_alt = d->nsect - 1;
		d->gpt_last = d->nsect - 2 - ent;
		d->gpt_partlba = 2;
		d->gpt_nent = DT_GPT_NENT;
		d->gpt_entsize = DT_GPT_ENTSIZE;
		d->diskguid[0] = '\0';
	} else if (d->nsect > 0xffffffffULL)
		return fail(err, esize, "%s", "the disk is larger than an MBR "
		    "can hold: use init gpt");
	return 0;
}

/*
 * The FFS fields of a 4.2BSD partition, as disklabel(8) gives a new one:
 * fsck_ffs stops with SIGFPE on an FFS2 whose label says fsize 0. newfs
 * writes its own values later.
 */
static void
ffs_fields(struct dt_part *p)
{
	if (p->fstype == FS_BSDFFS && p->fragblock == 0) {
		p->fragblock = DISKLABELV1_FFS_FRAGBLOCK(2048, 8);
		p->cpg = 1;
	}
}

/*
 * ext2 and FAT use the sectors at the start of a partition; FFS leaves the
 * first 8K alone, and swap the first page. The disklabel sector must not
 * be inside a new ext2 or FAT filesystem.
 */
static int
writes_start(int fs)
{
	return fs == DT_FS_EXT2 || fs == DT_FS_FAT16 || fs == DT_FS_FAT32;
}

static int
label_inside(const struct dt_disk *d, int fs, int letter, uint64_t off,
    uint64_t len, char *err, size_t esize)
{
	uint64_t a = align(d), next;

	if (!writes_start(fs))
		return 0;
	if (!d->haslabel || d->labelsect < off || d->labelsect >= off + len)
		return 0;
	next = (d->labelsect + a) / a * a;
	return fail(err, esize, "the disklabel is in sector %llu, inside %c; "
	    "%s would write over it (only ffs1, ffs2 and swap leave it "
	    "alone): start %c at %llu or later", (unsigned long long)
	    d->labelsect, letter, dt_fs_name(fs), letter,
	    (unsigned long long)next);
}

static int
create_part(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p;
	uint64_t off, len;
	int fs = op->fs, fstype = op->fstype, i = op->letter - 'a';

	if (op->letter == 'c')
		return fail(err, esize, "%s", "c is the whole disk: it is "
		    "always there");
	if (find_part(d, op->letter) != NULL)
		return fail(err, esize, "partition %c exists: delete it "
		    "first", op->letter);
	if (!d->haslabel) {
		if (label_waits(d, err, esize) == -1)
			return -1;
		if (d->obsd >= 0)
			new_label(d, d->outer[d->obsd].start,
			    d->outer[d->obsd].start + d->outer[d->obsd].size);
		else if (d->table == DT_TAB_NONE)
			new_label(d, 0, d->nsect);
		else
			return fail(err, esize, "the %s has no OpenBSD "
			    "partition: make one first (type=openbsd)",
			    what(d->table));
	}

	/* fs and fstype: each one gives the other. */
	if (fs == -1) {
		if (fstype == -1 || fstype == FS_BSDFFS)
			fs = DT_FS_FFS2;
		else if (fstype == FS_SWAP)
			fs = FS_SWAPFS;
		else
			fs = DT_FS_NONE;
	}
	if (fstype == -1)
		fstype = fs == DT_FS_NONE ? FS_BSDFFS : fs_fstype(fs);
	if (fs != DT_FS_NONE && fs_fstype(fs) != fstype)
		return fail(err, esize, "fs=%s needs fstype %s", fs == FS_SWAPFS
		    ? "swap" : dt_fs_name(fs), dt_fstype_name(fs_fstype(fs)));
	if (op->hasvlabel && check_vlabel(fs, op->vlabel, err, esize) == -1)
		return -1;
	if (op->hasmount) {
		if (check_mount(op->mount, err, esize) == -1)
			return -1;
		if (fstype == FS_SWAP && strcmp(op->mount, "none") != 0)
			return fail(err, esize, "%s", "swap has no mount point");
	}

	if (place(d, d->lfree, d->nlfree, op, writes_start(fs) ?
	    d->labelsect : UINT64_MAX, &off, &len, err, esize) == -1)
		return -1;
	if (check_fat(fs, len, d->secsize, err, esize) == -1 ||
	    label_inside(d, fs, op->letter, off, len, err, esize) == -1)
		return -1;
	p = &d->part[i];
	memset(p, 0, sizeof(*p));
	p->letter = op->letter;
	p->off = off;
	p->size = len;
	p->fstype = (uint8_t)fstype;
	ffs_fields(p);
	p->outer = -1;
	p->plan = DT_PLAN_NEW;
	if (fs != DT_FS_NONE && fs != FS_SWAPFS) {
		p->plan |= DT_PLAN_FORMAT;
		p->planfs = fs;
		p->fs.kind = fs;
		if (op->hasvlabel)
			dt_strlcpy(p->fs.label, op->vlabel,
			    sizeof(p->fs.label));
	}
	if (op->hasmount && strcmp(op->mount, "none") != 0)
		dt_strlcpy(p->mount, op->mount, sizeof(p->mount));
	if (i >= d->npart)
		d->npart = i + 1;
	op->slot = i;
	op->off = off;
	op->len = len;
	return 0;
}

/*
 * A logical entry, in the free space of the extended entry (Phase 15).
 * Its EBR goes in the sector before it, or at the start of the extended
 * entry when it is the first. The entries are numbered in the order of
 * the disk, so mbrN must be the number that the new entry gets.
 */
static int
create_logical(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_free fr[DT_MAXFREE];
	struct dt_disk *t;
	struct dt_outer *o;
	const struct dt_outer *e;
	const char *why;
	uint64_t off, len, lo, hi;
	uint8_t mbr = 0;
	char guid[40];
	int i, j, k, n, nl, openbsd, fs = op->fs, slot, idx[DT_MAXOUTER];

	if (dt_ext_slot(d) == -1)
		return fail(err, esize, "%s", "logical entries go in an "
		    "extended entry: make one first, with \"create mbrN "
		    "type=extended\"");
	if ((why = dt_logical_bad(d)) != NULL)
		return fail(err, esize, "disktool does not change this chain "
		    "of logical entries: %s", why);
	if (d->nouter >= DT_MAXOUTER)
		return fail(err, esize, "%s", "too many entries");
	if (parse_type(d, op->type, &mbr, guid, sizeof(guid), &openbsd, err,
	    esize) == -1)
		return -1;
	if (openbsd)
		return fail(err, esize, "%s", "the OpenBSD partition cannot be a "
		    "logical entry: OpenBSD does not boot from one");
	if (dt_mbr_isext(mbr))
		return fail(err, esize, "%s", "a logical entry cannot be an "
		    "extended entry");
	if (op->hasname || op->bootable != -1)
		return fail(err, esize, "%s", "name= and bootable= are for GPT "
		    "entries");
	if (op->active == 1)
		return fail(err, esize, "%s", "a logical entry cannot be active: "
		    "a BIOS boots only from the four entries of the MBR");
	if (fs == -1)
		fs = DT_FS_NONE;
	if (fs != DT_FS_NONE && fs != DT_FS_FAT16 && fs != DT_FS_FAT32 &&
	    fs != DT_FS_EXT2)
		return fail(err, esize, "%s", "an MBR or GPT entry takes fs= "
		    "fat16, fat32, ext2 or none; FFS goes in the disklabel");
	if (fs == DT_FS_FAT16 && strcmp(op->type, "msdata") == 0)
		mbr = 0x0e;
	if (op->hasvlabel && check_vlabel(fs, op->vlabel, err, esize) == -1)
		return -1;
	/*
	 * With no at=, mbrN says where: after the entry that is mbrN-1 now,
	 * and before the one that is mbrN now.
	 */
	nl = dt_logical_order(d, idx, DT_MAXOUTER);
	k = op->entry - 4;
	if (k > nl)
		return fail(err, esize, "the extended entry has %d logical "
		    "%s: the next one is mbr%d", nl, nl == 1 ? "entry" :
		    "entries", 4 + nl);
	e = &d->outer[dt_ext_slot(d)];
	lo = k == 0 ? e->start : d->outer[idx[k - 1]].start +
	    d->outer[idx[k - 1]].size;
	hi = k < nl ? d->outer[idx[k]].ebr : e->start + e->size;
	/* After another logical entry, the first sector is for the EBR. */
	n = 0;
	for (i = 0; i < d->nofree; i++) {
		if (!d->ofree[i].logical || (op->at[0] == '\0' &&
		    (d->ofree[i].start < lo || d->ofree[i].start >= hi)))
			continue;
		fr[n] = d->ofree[i];
		for (j = 0; j < nl; j++)
			if (d->outer[idx[j]].start < fr[n].start) {
				fr[n].start++;
				fr[n].size--;
				break;
			}
		n++;
	}
	if (n == 0)
		return fail(err, esize, "the extended entry has no free space "
		    "for mbr%d%s", op->entry, op->at[0] == '\0' && nl > 0 ?
		    ": give at= for another place, and the number it gets" :
		    "");
	if (place(d, fr, n, op, UINT64_MAX, &off, &len, err, esize) == -1)
		return -1;
	if (check_fat(fs, len, d->secsize, err, esize) == -1)
		return -1;

	if ((t = malloc(sizeof(*t))) == NULL)
		return fail(err, esize, "%s", "out of memory");
	*t = *d;
	slot = t->nouter++;
	o = &t->outer[slot];
	memset(o, 0, sizeof(*o));
	memset(&t->outerfs[slot], 0, sizeof(t->outerfs[0]));
	o->index = DT_MAXOUTER;
	o->start = off;
	o->size = len;
	o->mbrtype = mbr;
	o->plan = DT_PLAN_NEW;
	if (fs != DT_FS_NONE) {
		o->plan |= DT_PLAN_FORMAT;
		o->planfs = fs;
		t->outerfs[slot].kind = fs;
		if (op->hasvlabel)
			dt_strlcpy(t->outerfs[slot].label, op->vlabel,
			    sizeof(t->outerfs[0].label));
	}
	if (dt_logical_fix(t, err, esize) == -1 ||
	    (fs != DT_FS_NONE && logical_device(t, slot, err, esize) == -1)) {
		free(t);
		return -1;
	}
	if (o->index != op->entry) {
		k = o->index;
		free(t);
		return fail(err, esize, "a logical entry at sector %llu is mbr%d, "
		    "not mbr%d: logical entries are numbered in the order of "
		    "the disk", (unsigned long long)off, k, op->entry);
	}
	*d = *t;
	free(t);
	op->slot = slot;
	op->off = off;
	op->len = len;
	if (fs != DT_FS_NONE) {
		dt_disk_check(d);
		give_letter(d, slot, fs, op);
	}
	return 0;
}

static int
create_outer(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_free fr[DT_MAXFREE];
	struct dt_outer *o;
	uint64_t off, len;
	uint8_t mbr = 0;
	char guid[40];
	int i, nfr, openbsd, ext, fs = op->fs;

	if (get_outer(d, op, &i, err, esize) == -1)
		return -1;
	if (d->table == DT_TAB_MBR && op->entry >= 4)
		return create_logical(d, op, err, esize);
	if (find_outer(d, op->entry) != -1)
		return fail(err, esize, "%s entry %d exists: delete it first",
		    what(d->table), op->entry);
	if (op->entry > (d->table == DT_TAB_GPT ? 127 : 3))
		return fail(err, esize, "%s entries are %s", what(d->table),
		    d->table == DT_TAB_GPT ? "gpt0 to gpt127" : "mbr0 to mbr3");
	if (d->nouter >= DT_MAXOUTER)
		return fail(err, esize, "%s", "too many entries");
	if (parse_type(d, op->type, &mbr, guid, sizeof(guid), &openbsd, err,
	    esize) == -1)
		return -1;
	if (openbsd && d->obsd >= 0)
		return fail(err, esize, "the disk has an OpenBSD partition "
		    "already (%s %d)", what(d->table),
		    d->outer[d->obsd].index);
	if (openbsd && d->haslabel)
		return fail(err, esize, "%s", "the disk has a disklabel "
		    "outside an OpenBSD partition");
	ext = d->table == DT_TAB_MBR && dt_mbr_isext(mbr);
	if (ext && (i = dt_ext_slot(d)) != -1)
		return fail(err, esize, "the MBR has an extended entry already "
		    "(MBR entry %d): logical entries go in it",
		    d->outer[i].index);
	if (ext && ((fs != -1 && fs != DT_FS_NONE) || op->hasvlabel))
		return fail(err, esize, "%s", "an extended entry holds logical "
		    "entries, not a filesystem");
	if (ext && op->active == 1)
		return fail(err, esize, "%s", "an extended entry cannot be "
		    "active: a BIOS boots from an entry with a system");
	if (fs == -1)
		fs = DT_FS_NONE;
	if (fs != DT_FS_NONE && fs != DT_FS_FAT16 && fs != DT_FS_FAT32 &&
	    fs != DT_FS_EXT2)
		return fail(err, esize, "%s", "an MBR or GPT entry takes fs= "
		    "fat16, fat32, ext2 or none; FFS goes in the disklabel");
	if (openbsd && fs != DT_FS_NONE)
		return fail(err, esize, "%s", "the OpenBSD partition holds the "
		    "disklabel: put filesystems in its partitions");
	/* On MBR, msdata names the FAT type: 0E for FAT16, 0C for FAT32. */
	if (d->table == DT_TAB_MBR && fs == DT_FS_FAT16 &&
	    strcmp(op->type, "msdata") == 0)
		mbr = 0x0e;
	if (op->hasvlabel && check_vlabel(fs, op->vlabel, err, esize) == -1)
		return -1;
	if (d->table == DT_TAB_MBR && (op->hasname || op->bootable != -1))
		return fail(err, esize, "%s", "name= and bootable= are for GPT "
		    "entries");
	if (d->table == DT_TAB_GPT && op->active != -1)
		return fail(err, esize, "%s", "active= is for MBR entries; a "
		    "GPT entry takes bootable=");
	if (op->hasname && check_name(op->name, err, esize) == -1)
		return -1;
	nfr = frees(d, 0, fr);
	if (place(d, fr, nfr, op, UINT64_MAX, &off, &len, err, esize) == -1)
		return -1;
	if (d->table == DT_TAB_MBR && off + len > 0xffffffffULL)
		return fail(err, esize, "%s", "an MBR entry must end before "
		    "sector 2^32");
	if (check_fat(fs, len, d->secsize, err, esize) == -1)
		return -1;

	o = &d->outer[d->nouter];
	memset(o, 0, sizeof(*o));
	memset(&d->outerfs[d->nouter], 0, sizeof(d->outerfs[0]));
	o->index = op->entry;
	o->start = off;
	o->size = len;
	o->openbsd = openbsd;
	o->plan = DT_PLAN_NEW;
	if (ext) {
		o->extended = 1;
		o->ebr = off;
	}
	if (d->table == DT_TAB_MBR) {
		o->mbrtype = mbr;
		if (op->active == 1) {
			for (i = 0; i < d->nouter; i++)
				d->outer[i].active = 0;
			o->active = 1;
		}
	} else {
		dt_strlcpy(o->type, guid, sizeof(o->type));
		if (op->hasname)
			dt_strlcpy(o->name, op->name, sizeof(o->name));
		if (op->bootable == 1) {
			o->attrs |= 4;
			o->active = 1;
		}
	}
	if (fs != DT_FS_NONE) {
		o->plan |= DT_PLAN_FORMAT;
		o->planfs = fs;
		d->outerfs[d->nouter].kind = fs;
		if (op->hasvlabel)
			dt_strlcpy(d->outerfs[d->nouter].label, op->vlabel,
			    sizeof(d->outerfs[0].label));
	}
	if (openbsd)
		d->obsd = d->nouter;
	op->slot = d->nouter;
	op->off = off;
	op->len = len;
	d->nouter++;
	if (fs != DT_FS_NONE) {
		dt_disk_check(d);
		give_letter(d, op->slot, fs, op);
	}
	return 0;
}

static int
delete_part(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p;
	const char *why;

	if (get_part(d, op, &p, err, esize) == -1)
		return -1;
	if (p->origin == DT_FROM_OUTER)
		return fail(err, esize, "%c comes from %s %d: delete that "
		    "entry instead", p->letter, what(d->table),
		    d->outer[p->outer].index);
	if ((why = in_use(p, 0)) != NULL)
		return fail(err, esize, "%c %s", p->letter, why);
	op->slot = op->letter - 'a';
	memset(p, 0, sizeof(*p));
	p->outer = -1;
	return 0;
}

static int
delete_outer(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p;
	char own[DT_MAXPART + 1];
	int i, k, n = 0, idx[DT_MAXOUTER];

	if (get_outer(d, op, &i, err, esize) == -1)
		return -1;
	if (d->outer[i].extended && !dt_logical(d, i) &&
	    dt_logical_order(d, idx, DT_MAXOUTER) > 0)
		return fail(err, esize, "%s", "the extended entry holds logical "
		    "entries: delete them first");
	if (outer_free(d, i, "delete", err, esize) == -1)
		return -1;
	if (d->outer[i].openbsd) {
		for (k = 0; k < d->npart; k++) {
			p = &d->part[k];
			if (p->letter != 0 && p->letter != 'c' &&
			    p->origin != DT_FROM_OUTER)
				own[n++] = (char)p->letter;
		}
		own[n] = '\0';
		if (n > 0)
			return fail(err, esize, "the OpenBSD partition still "
			    "holds %s: delete %s first", own, n == 1 ? "it" :
			    "them");
		memset(d->part, 0, sizeof(d->part));
		d->haslabel = 0;
		d->newlabel = 0;
		d->labelback = 0;
		d->npart = 0;
		d->obsd = -1;
	} else if ((p = outer_letter(d, i)) != NULL) {
		/* The saved letter would be stale. */
		op->dropped = p->letter;
		memset(p, 0, sizeof(*p));
		p->outer = -1;
	}
	op->slot = i;
	for (k = i; k + 1 < d->nouter; k++) {
		d->outer[k] = d->outer[k + 1];
		d->outerfs[k] = d->outerfs[k + 1];
	}
	d->nouter--;
	if (d->obsd > i)
		d->obsd--;
	/* The logical entries after it get lower numbers. */
	return dt_logical_fix(d, err, esize);
}

static int
op_type(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p;
	struct dt_outer *o;
	const char *why;
	uint8_t mbr;
	char guid[40];
	int i, openbsd;

	if (op->letter != 0) {
		if (get_part(d, op, &p, err, esize) == -1)
			return -1;
		if (p->origin == DT_FROM_OUTER)
			return fail(err, esize, "%c comes from %s %d: change "
			    "the type of that entry", p->letter, what(d->table),
			    d->outer[p->outer].index);
		if ((why = in_use(p, 0)) != NULL)
			return fail(err, esize, "%c %s", p->letter, why);
		if ((p->plan & DT_PLAN_FORMAT) &&
		    fs_fstype(p->planfs) != op->fstype)
			return fail(err, esize, "%c gets a new %s: its fstype "
			    "stays %s", p->letter, dt_fs_name(p->planfs),
			    dt_fstype_name(fs_fstype(p->planfs)));
		op->was_fstype = p->fstype;
		op->slot = op->letter - 'a';
		p->fstype = (uint8_t)op->fstype;
		ffs_fields(p);
		p->plan |= DT_PLAN_CHANGED;
		return 0;
	}
	if (get_outer(d, op, &i, err, esize) == -1)
		return -1;
	o = &d->outer[i];
	if (outer_free(d, i, "change", err, esize) == -1)
		return -1;
	if (parse_type(d, op->type, &mbr, guid, sizeof(guid), &openbsd, err,
	    esize) == -1)
		return -1;
	if (d->table == DT_TAB_MBR && dt_mbr_isext(mbr))
		return fail(err, esize, "%s", "an extended entry is made with "
		    "\"create mbrN type=extended\", not with a new type");
	if (openbsd && dt_logical(d, i))
		return fail(err, esize, "%s", "the OpenBSD partition cannot be a "
		    "logical entry: OpenBSD does not boot from one");
	if (openbsd != o->openbsd)
		return fail(err, esize, "%s", "a type to or from OpenBSD: "
		    "delete the entry and make a new one");
	op->slot = i;
	if (d->table == DT_TAB_MBR)
		o->mbrtype = mbr;
	else
		dt_strlcpy(o->type, guid, sizeof(o->type));
	o->plan |= DT_PLAN_CHANGED;
	return 0;
}

static int
op_flags(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_outer *o;
	int i, k;

	if (get_outer(d, op, &i, err, esize) == -1)
		return -1;
	o = &d->outer[i];
	if (d->table == DT_TAB_MBR && (op->hasname || op->bootable != -1))
		return fail(err, esize, "%s", "name= and bootable= are for GPT "
		    "entries; an MBR entry takes active=");
	if (d->table == DT_TAB_GPT && op->active != -1)
		return fail(err, esize, "%s", "active= is for MBR entries; a "
		    "GPT entry takes bootable=");
	if (op->active == 1 && dt_logical(d, i))
		return fail(err, esize, "%s", "a logical entry cannot be active: "
		    "a BIOS boots only from the four entries of the MBR");
	if (op->hasname && check_name(op->name, err, esize) == -1)
		return -1;
	op->slot = i;
	if (op->active == 1)
		for (k = 0; k < d->nouter; k++)
			d->outer[k].active = 0;
	if (op->active != -1)
		o->active = op->active;
	if (op->hasname)
		dt_strlcpy(o->name, op->name, sizeof(o->name));
	if (op->bootable == 1) {
		o->attrs |= 4;
		o->active = 1;
	} else if (op->bootable == 0) {
		o->attrs &= ~(uint64_t)4;
		o->active = 0;
	}
	o->plan |= DT_PLAN_CHANGED;
	return 0;
}

static int
op_mount(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p;

	if (get_part(d, op, &p, err, esize) == -1)
		return -1;
	if (check_mount(op->mount, err, esize) == -1)
		return -1;
	if (strcmp(op->mount, "none") != 0 && p->fstype != FS_BSDFFS &&
	    p->fstype != FS_MSDOS && p->fstype != FS_EXT2FS)
		return fail(err, esize, "%c has fstype %s: only 4.2BSD, MSDOS "
		    "and ext2fs take a mount point", p->letter,
		    dt_fstype_name(p->fstype));
	dt_strlcpy(op->was, p->mount, sizeof(op->was));
	if (strcmp(op->mount, "none") == 0)
		p->mount[0] = '\0';
	else
		dt_strlcpy(p->mount, op->mount, sizeof(p->mount));
	p->mounted = 0;
	p->plan |= DT_PLAN_CHANGED;
	op->slot = op->letter - 'a';
	return 0;
}

static int
op_format(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p;
	struct dt_fs *fs;
	const char *why;
	int i;

	if (op->fs == DT_FS_NONE || op->fs == FS_SWAPFS)
		return fail(err, esize, "%s", "format makes a filesystem: give "
		    "fs=ffs1, ffs2, fat16, fat32 or ext2 (for swap, change "
		    "the fstype)");
	if (op->hasvlabel && check_vlabel(op->fs, op->vlabel, err, esize) ==
	    -1)
		return -1;
	if (op->letter != 0) {
		if (get_part(d, op, &p, err, esize) == -1)
			return -1;
		if (p->origin == DT_FROM_OUTER)
			return fail(err, esize, "%c comes from %s %d: format "
			    "that entry", p->letter, what(d->table),
			    d->outer[p->outer].index);
		if ((why = in_use(p, 1)) != NULL)
			return fail(err, esize, "%c %s", p->letter, why);
		if (check_fat(op->fs, p->size, d->secsize, err, esize) == -1 ||
		    label_inside(d, op->fs, p->letter, p->off, p->size, err,
		    esize) == -1)
			return -1;
		op->slot = op->letter - 'a';
		op->was_fs = p->fs.kind;
		op->was_fstype = p->fstype;
		p->fstype = (uint8_t)fs_fstype(op->fs);
		ffs_fields(p);
		fs = &p->fs;
		p->plan |= DT_PLAN_FORMAT;
		p->planfs = op->fs;
	} else {
		if (get_outer(d, op, &i, err, esize) == -1 ||
		    logical_device(d, i, err, esize) == -1)
			return -1;
		if (d->outer[i].openbsd)
			return fail(err, esize, "%s", "the OpenBSD partition "
			    "holds the disklabel: format its partitions");
		if (op->fs != DT_FS_FAT16 && op->fs != DT_FS_FAT32 &&
		    op->fs != DT_FS_EXT2)
			return fail(err, esize, "%s", "an MBR or GPT entry "
			    "takes fat16, fat32 or ext2; FFS goes in the "
			    "disklabel");
		if (outer_free(d, i, "format", err, esize) == -1)
			return -1;
		if (check_fat(op->fs, d->outer[i].size, d->secsize, err,
		    esize) == -1)
			return -1;
		op->slot = i;
		op->was_fs = d->outerfs[i].kind;
		fs = &d->outerfs[i];
		d->outer[i].plan |= DT_PLAN_FORMAT;
		d->outer[i].planfs = op->fs;
		give_letter(d, i, op->fs, op);
	}
	memset(fs, 0, sizeof(*fs));
	fs->kind = op->fs;
	if (op->hasvlabel)
		dt_strlcpy(fs->label, op->vlabel, sizeof(fs->label));
	return 0;
}

static int
op_check(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p = NULL;
	struct dt_fs *fs;
	int i, *plan;

	if (op->letter != 0) {
		if ((p = find_part(d, op->letter)) == NULL)
			return fail(err, esize, "there is no partition %c",
			    op->letter);
		if (p->use & (DT_USE_MOUNTED | DT_USE_SWAP))
			return fail(err, esize, "%c %s: check it when it is "
			    "not in use", p->letter, in_use(p, 0));
		fs = &p->fs;
		plan = &p->plan;
		op->slot = op->letter - 'a';
	} else {
		if (get_outer(d, op, &i, err, esize) == -1 ||
		    logical_device(d, i, err, esize) == -1)
			return -1;
		if ((p = outer_letter(d, i)) != NULL &&
		    (p->use & (DT_USE_MOUNTED | DT_USE_SWAP)))
			return fail(err, esize, "its letter %c %s: check it "
			    "when it is not in use", p->letter, in_use(p, 0));
		fs = &d->outerfs[i];
		plan = &d->outer[i].plan;
		op->slot = i;
	}
	switch (fs->kind) {
	case DT_FS_FFS1: case DT_FS_FFS2: case DT_FS_FAT12: case DT_FS_FAT16:
	case DT_FS_FAT32: case DT_FS_EXT2:
		break;
	case DT_FS_NONE:
		return fail(err, esize, "%s", "there is no filesystem to "
		    "check");
	default:
		return fail(err, esize, "there is no check for %s in OpenBSD",
		    dt_fs_name(fs->kind));
	}
	/* fsck would read past the end, and a repair would write there. */
	if (strcmp(fs->problem, DT_FS_TOOBIG) == 0)
		return fail(err, esize, "%s: fsck would read past the end of "
		    "the partition%s", DT_FS_TOOBIG, op->repair ?
		    ", and repair would write there" : "");
	op->was_fs = fs->kind;
	*plan |= DT_PLAN_CHECK | (op->repair ? DT_PLAN_REPAIR : 0);
	if (op->letter == 0)
		give_letter(d, op->slot, fs->kind, op);
	return 0;
}

/*
 * Relabel (Phase 10): a new label for a FAT or ext2 filesystem, written by
 * fatlabel or e2label from the ports (D17). The label shows on the letter
 * and on its MBR or GPT entry.
 */
static int
op_relabel(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p;
	struct dt_fs *fs, *other = NULL;
	const char *why;
	int i, kind, *plan;

	if (op->letter != 0) {
		if (get_part(d, op, &p, err, esize) == -1)
			return -1;
		if ((why = in_use(p, 1)) != NULL)
			return fail(err, esize, "%c %s", p->letter, why);
		fs = &p->fs;
		plan = &p->plan;
		op->slot = op->letter - 'a';
		op->off = p->off;
		op->len = p->size;
		if (p->origin == DT_FROM_OUTER)
			other = &d->outerfs[p->outer];
	} else {
		if (get_outer(d, op, &i, err, esize) == -1 ||
		    logical_device(d, i, err, esize) == -1)
			return -1;
		if (d->outer[i].openbsd)
			return fail(err, esize, "%s", "the OpenBSD partition "
			    "holds the disklabel: relabel its partitions");
		if (outer_free(d, i, "relabel", err, esize) == -1)
			return -1;
		fs = &d->outerfs[i];
		plan = &d->outer[i].plan;
		op->slot = i;
		op->off = d->outer[i].start;
		op->len = d->outer[i].size;
		if ((p = outer_letter(d, i)) != NULL)
			other = &p->fs;
	}
	kind = fs->kind;
	if (kind == DT_FS_NONE && p != NULL && p->fstype == FS_SWAP)
		return fail(err, esize, "%s", "swap takes no label");
	if (kind == DT_FS_NONE)
		return fail(err, esize, "%s", "there is no filesystem to "
		    "relabel");
	if (check_vlabel(kind, op->vlabel, err, esize) == -1)
		return -1;
	/* An image gets its tables only: no tool runs on it. */
	if (!d->image && kind == DT_FS_EXT2 && dt_e2label() == NULL)
		return fail(err, esize, "%s", "relabel of ext2 needs e2label: "
		    "install the e2fsprogs package");
	if (!d->image && kind != DT_FS_EXT2 && dt_fatlabel() == NULL)
		return fail(err, esize, "%s", "relabel of FAT needs fatlabel: "
		    "install the dosfstools package");
	op->was_fs = kind;
	dt_strlcpy(op->was, fs->label, sizeof(op->was));
	dt_strlcpy(fs->label, op->vlabel, sizeof(fs->label));
	if (other != NULL && other->kind == kind)
		dt_strlcpy(other->label, op->vlabel, sizeof(other->label));
	*plan |= DT_PLAN_RELABEL;
	if (op->letter == 0)
		give_letter(d, op->slot, kind, op);
	return 0;
}

/*
 * uuid (Phase 12): a new random UUID for an ext2 (tune2fs -U of
 * e2fsprogs), or a new volume ID for a FAT (mlabel -n of mtools, D29).
 * ext3 and ext4 get none (D35); an ext2 whose checksums use the UUID is
 * refused (D30): tune2fs rewrites them all, more than a backup holds.
 */
static int
op_uuid(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p;
	struct dt_fs *fs, *other = NULL;
	const char *why;
	int i, kind, *plan;

	if (op->letter != 0) {
		if (get_part(d, op, &p, err, esize) == -1)
			return -1;
		if ((why = in_use(p, 1)) != NULL)
			return fail(err, esize, "%c %s", p->letter, why);
		fs = &p->fs;
		plan = &p->plan;
		op->slot = op->letter - 'a';
		op->off = p->off;
		op->len = p->size;
		if (p->origin == DT_FROM_OUTER)
			other = &d->outerfs[p->outer];
	} else {
		if (get_outer(d, op, &i, err, esize) == -1 ||
		    logical_device(d, i, err, esize) == -1)
			return -1;
		if (d->outer[i].openbsd)
			return fail(err, esize, "%s", "the OpenBSD partition "
			    "holds the disklabel: give its partitions a new "
			    "UUID");
		if (outer_free(d, i, "uuid", err, esize) == -1)
			return -1;
		fs = &d->outerfs[i];
		plan = &d->outer[i].plan;
		op->slot = i;
		op->off = d->outer[i].start;
		op->len = d->outer[i].size;
		if ((p = outer_letter(d, i)) != NULL)
			other = &p->fs;
	}
	kind = fs->kind;
	switch (kind) {
	case DT_FS_EXT2:
	case DT_FS_FAT12:
	case DT_FS_FAT16:
	case DT_FS_FAT32:
		break;
	case DT_FS_NONE:
		return fail(err, esize, "%s", "there is no filesystem to give "
		    "a new UUID");
	case DT_FS_EXT3:
	case DT_FS_EXT4:
		return fail(err, esize, "OpenBSD does not support %s, and "
		    "disktool gives it no new UUID", dt_fs_name(kind));
	default:
		return fail(err, esize, "only ext2 and FAT get a new UUID; "
		    "this is %s", dt_fs_name(kind));
	}
	if (kind == DT_FS_EXT2 && (fs->ext_rocompat & 0x400) &&
	    !(fs->ext_incompat & 0x2000))
		return fail(err, esize, "%s", "the ext2 has metadata_csum: its "
		    "checksums use the UUID, and tune2fs would write each "
		    "one again, more than a backup holds");
	if (kind == DT_FS_EXT2 && (fs->ext_rocompat & 0x10))
		return fail(err, esize, "%s", "the ext2 has uninit_bg: the "
		    "checksum of each group descriptor uses the UUID, and "
		    "tune2fs would write each one again");
	/* An image gets its tables only: no tool runs on it. */
	if (!d->image && kind == DT_FS_EXT2 && dt_tune2fs() == NULL)
		return fail(err, esize, "%s", "a new UUID for ext2 needs "
		    "tune2fs: install the e2fsprogs package");
	if (!d->image && kind != DT_FS_EXT2 && dt_mlabel() == NULL)
		return fail(err, esize, "%s", "a new volume ID for FAT needs "
		    "mlabel: install the mtools package");
	op->was_fs = kind;
	dt_strlcpy(op->was, fs->uuid, sizeof(op->was));
	/* mlabel -n takes the label away unless it is given again (U0). */
	dt_strlcpy(op->vlabel, fs->label, sizeof(op->vlabel));
	dt_strlcpy(fs->uuid, "new", sizeof(fs->uuid));
	if (other != NULL && other->kind == kind)
		dt_strlcpy(other->uuid, "new", sizeof(other->uuid));
	*plan |= DT_PLAN_UUID;
	if (op->letter == 0)
		give_letter(d, op->slot, kind, op);
	return 0;
}

static const char *base(const char *);

/*
 * Mount and unmount now (Phase 10, D16): why the screen does not mount
 * letter p of d now (or unmount it, when it is mounted; or swap it on or
 * off), in buf; NULL when it may. ro: a read-only mount.
 */
const char *
dt_now_refused(const struct dt_disk *d, const struct dt_part *p, int ro,
    char *buf, size_t size)
{
	if (d->image)
		snprintf(buf, size, "%s is an image, not a disk of this system: "
		    "attach it with vnconfig(8)", base(d->name));
	else if (p->letter == 0)
		snprintf(buf, size, "%s", "the kernel shows no letter for it");
	else if (p->use & DT_USE_RAID)
		snprintf(buf, size, "%c is a softraid chunk: bioctl attaches "
		    "it (s), not mount", p->letter);
	else if (p->use & DT_USE_MOUNTED) {
		if (strcmp(p->mount, "/") != 0 && strcmp(p->mount, "/usr") !=
		    0 && strcmp(p->mount, "/var") != 0)
			return NULL;
		snprintf(buf, size, "the system needs %s to run: disktool does "
		    "not unmount it", p->mount);
	} else if ((p->use & DT_USE_SWAP) || p->fstype == FS_SWAP)
		return NULL;
	else if (p->fs.kind == DT_FS_NONE)
		snprintf(buf, size, "%c has no filesystem to mount", p->letter);
	else if (p->fs.kind != DT_FS_FFS1 && p->fs.kind != DT_FS_FFS2 &&
	    p->fs.kind != DT_FS_FAT12 && p->fs.kind != DT_FS_FAT16 &&
	    p->fs.kind != DT_FS_FAT32 && p->fs.kind != DT_FS_EXT2)
		snprintf(buf, size, "disktool mounts FFS, FAT and ext2, not %s",
		    dt_fs_name(p->fs.kind));
	else if (!ro && (p->fs.kind == DT_FS_FFS1 || p->fs.kind ==
	    DT_FS_FFS2) && strcmp(p->fs.problem, "not clean") == 0)
		snprintf(buf, size, "the FFS on %c is not clean: check it first "
		    "(c), or mount it read-only", p->letter);
	else
		return NULL;
	return buf;
}

/*
 * New DUID (Phase 10). The DUIDs of the disks of the system, from
 * hw.disknames, read before pledge (main.c): a new DUID is none of them.
 */
static char duids[1024] = ",";

void
dt_set_duids(const char *disknames)
{
	const char *p, *colon, *end;

	dt_strlcpy(duids, ",", sizeof(duids));
	for (p = disknames; p != NULL && *p != '\0'; p = end) {
		if ((end = strchr(p, ',')) == NULL)
			end = p + strlen(p);
		if ((colon = memchr(p, ':', (size_t)(end - p))) != NULL &&
		    end - colon - 1 == 16) {
			strncat(duids, colon + 1, 16);
			strlcat(duids, ",", sizeof(duids));
		}
		if (*end == ',')
			end++;
	}
}

static int
duid_taken(const char *duid)
{
	char look[20];

	snprintf(look, sizeof(look), ",%s,", duid);
	return strcasestr(duids, look) != NULL;
}

/*
 * A new DUID, at random: not 0 and not the DUID of a disk of the system.
 * DISKTOOL_NEWDUID gives it instead, for the golden tests.
 */
int
dt_new_duid(char *buf, size_t size)
{
	const char *e = getenv("DISKTOOL_NEWDUID");
	uint8_t u[8];
	int i, tries;

	if (e != NULL && strlen(e) == 16) {
		dt_strlcpy(buf, e, size);
		return 0;
	}
	for (tries = 0; tries < 100; tries++) {
		arc4random_buf(u, sizeof(u));
		for (i = 0; i < 8; i++)
			snprintf(buf + 2 * i, size - 2 * i, "%02x", u[i]);
		if (strcmp(buf, "0000000000000000") != 0 && !duid_taken(buf))
			return 0;
	}
	return -1;
}

static int
op_duid(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	const struct dt_part *p;
	const char *why;
	int k;

	if (!d->haslabel)
		return fail(err, esize, "%s", "the disk has no disklabel, which "
		    "holds the DUID");
	if (strcmp(op->newduid, "0000000000000000") == 0)
		return fail(err, esize, "%s", "a DUID is not 0");
	if (strcmp(op->newduid, d->duid) == 0)
		return fail(err, esize, "%s is the DUID now", op->newduid);
	if (duid_taken(op->newduid))
		return fail(err, esize, "%s is the DUID of a disk of this "
		    "system", op->newduid);
	/* D19: nothing of the disk in use. */
	for (k = 0; k < d->npart; k++) {
		p = &d->part[k];
		if (p->letter != 0 && (why = in_use(p, 0)) != NULL)
			return fail(err, esize, "%c %s: a new DUID needs a disk "
			    "with nothing in use", p->letter, why);
	}
	dt_strlcpy(op->was, d->duid, sizeof(op->was));
	dt_strlcpy(d->duid, op->newduid, sizeof(d->duid));
	return 0;
}

/*
 * The fstab text in, with each line whose first field is OLD.x (any case)
 * now NEW.x; the rest of each line stays as it is. Returns the number of
 * lines changed, or -1 when out is too small.
 */
int
dt_fstab_duid(const char *in, const char *old, const char *new, char *out,
    size_t size)
{
	const char *line, *next;
	size_t len, o = 0;
	int n = 0, hit;

	for (line = in; *line != '\0'; line = next) {
		if ((next = strchr(line, '\n')) != NULL)
			next++;
		else
			next = line + strlen(line);
		len = (size_t)(next - line);
		hit = len > 18 && strncasecmp(line, old, 16) == 0 &&
		    line[16] == '.' && line[17] >= 'a' && line[17] <= 'p' &&
		    (line[18] == ' ' || line[18] == '\t');
		if (o + len + 1 > size)
			return -1;
		memcpy(out + o, line, len);
		if (hit) {
			memcpy(out + o, new, 16);
			n++;
		}
		o += len;
	}
	out[o] = '\0';
	return n;
}

/* Resize. */

/*
 * The most that letter p can be: up to the next letter after it, or the
 * end of the OpenBSD area. The start stays.
 */
static uint64_t
room_part(const struct dt_disk *d, const struct dt_part *p)
{
	const struct dt_part *q;
	uint64_t end = d->bend < d->nsect ? d->bend : d->nsect;
	uint64_t pend = p->off + p->size;
	int k;

	for (k = 0; k < d->npart; k++) {
		q = &d->part[k];
		if (q == p || q->letter == 0 || q->letter == 'c')
			continue;
		if (q->off >= pend && q->off < end)
			end = q->off;
		else if (q->off < pend && q->off + q->size > pend)
			end = pend;
	}
	return end > p->off ? end - p->off : 0;
}

/* The most that outer entry i can be: up to the next entry after it. */
static uint64_t
room_outer(const struct dt_disk *d, int i)
{
	const struct dt_outer *o = &d->outer[i], *q;
	uint64_t end, oend = o->start + o->size, lo;
	int k;

	if (dt_logical(d, i)) {
		dt_logical_room(d, i, &lo, &end);
		return end > o->start ? end - o->start : 0;
	}
	if (d->table == DT_TAB_GPT)
		end = d->gpt_last + 1;
	else
		end = 0xffffffffULL;
	if (end > d->nsect)
		end = d->nsect;
	for (k = 0; k < d->nouter; k++) {
		q = &d->outer[k];
		if (k == i || (d->table == DT_TAB_MBR && (q->index >= 4 ||
		    q->mbrtype == 0xee)))
			continue;
		if (q->start >= oend && q->start < end)
			end = q->start;
		else if (q->start < oend && q->start + q->size > oend)
			end = oend;
	}
	return end > o->start ? end - o->start : 0;
}

/*
 * The new size of who, which is now sectors: size= counts "rest" and N%
 * from the most it can be.
 */
static int
new_size(const struct dt_disk *d, const struct dt_op *op, const char *who,
    uint64_t now, uint64_t most, uint64_t *len, char *err, size_t esize)
{
	char hs[16];

	if (parse_amount(op->size, d, most, 1, len, err, esize) == -1)
		return -1;
	if (*len == 0)
		return fail(err, esize, "%s", "the size is less than one "
		    "sector");
	if (*len >= now && most <= now && (*len > now ||
	    strcmp(op->size, "rest") == 0))
		return fail(err, esize, "there is no free space right after "
		    "%s: it cannot grow", who);
	if (*len > most) {
		dt_human(most * d->secsize, hs, sizeof(hs));
		return fail(err, esize, "%s can grow to %s (%llu sectors) at "
		    "most: there the free space after it ends", who, hs,
		    (unsigned long long)most);
	}
	if (*len == now) {
		dt_human(now * d->secsize, hs, sizeof(hs));
		return fail(err, esize, "%s is %s (%llu sectors) already", who,
		    hs, (unsigned long long)now);
	}
	return 0;
}

/* The fragments that growfs makes of an FFS in frags fragments. */
static uint64_t
growfs_frags(const struct dt_fs *fs, uint64_t frags)
{
	uint64_t fpg = fs->ffs_fpg, ncg, tail;

	ncg = (frags + fpg - 1) / fpg;
	tail = frags % fpg;
	if (tail != 0 && tail < (ncg - 1) * fpg + fs->ffs_dblkno)
		return (ncg - 1) * fpg;
	return frags;
}

/*
 * Can growfs grow the FFS fs of who to a partition of len sectors? growfs
 * of OpenBSD adds whole cylinder groups only: it leaves out a last group
 * that is not whole (spike R3), and fails when the filesystem then does
 * not grow. *bytes is the size it makes.
 */
static int
growfs_fits(const struct dt_disk *d, const struct dt_fs *fs, const char *who,
    uint64_t len, uint64_t *bytes, char *err, size_t esize)
{
	uint64_t frags, min, minsect;
	char hg[16], hm[16];

	if (fs->ffs_fpg == 0 || fs->ffs_fsize == 0)
		return fail(err, esize, "%s gets a new filesystem in this "
		    "queue: resize it in a new queue", who);
	frags = len * d->secsize / fs->ffs_fsize;
	*bytes = growfs_frags(fs, frags) * fs->ffs_fsize;
	if (growfs_frags(fs, frags) > fs->ffs_frags)
		return 0;
	if (fs->ffs_frags < fs->ffs_fpg)
		min = fs->ffs_frags + 1;
	else
		min = (fs->ffs_frags / fs->ffs_fpg + 1) * fs->ffs_fpg;
	minsect = (min * fs->ffs_fsize + d->secsize - 1) / d->secsize;
	dt_human((uint64_t)fs->ffs_fpg * fs->ffs_fsize, hg, sizeof(hg));
	dt_human(minsect * d->secsize, hm, sizeof(hm));
	return fail(err, esize, "%s holds %s: growfs adds whole cylinder groups "
	    "of %s only, so %s must be %s (%llu sectors) at least", who,
	    dt_fs_name(fs->kind), hg, who, hm, (unsigned long long)minsect);
}

/*
 * Can the filesystem fs of who get the size len? FFS grows with growfs;
 * ext2 grows and gets smaller with resize2fs (e2fsprogs package); swap,
 * and a partition with no filesystem, change in the tables only.
 */
static int
resizable(const struct dt_disk *d, const struct dt_fs *fs, const char *who,
    int outer, int grow, uint64_t len, char *err, size_t esize)
{
	char hs[16];

	if (fs->kind != DT_FS_NONE && fs->problem[0] != '\0')
		return fail(err, esize, "the %s filesystem on %s: %s: disktool "
		    "does not resize it", dt_fs_name(fs->kind), who,
		    fs->problem);
	switch (fs->kind) {
	case DT_FS_NONE:
		return 0;
	case DT_FS_FFS1:
	case DT_FS_FFS2:
		if (outer)
			return fail(err, esize, "%s holds %s: disktool resizes "
			    "FFS in the disklabel only", who,
			    dt_fs_name(fs->kind));
		if (!grow)
			return fail(err, esize, "%s holds %s: no tool makes FFS "
			    "smaller, only larger", who, dt_fs_name(fs->kind));
		return 0;
	case DT_FS_EXT2:
		if (!d->image && dt_resize2fs() == NULL)
			return fail(err, esize, "%s holds ext2: a resize needs "
			    "resize2fs and e2fsck from the e2fsprogs package",
			    who);
		/*
		 * A filesystem that this queue makes or resizes has no
		 * figures yet: a new ext2 can hold more than a small size
		 * (its metadata), and only apply would find that out.
		 */
		if (!grow && !fs->have_space)
			return fail(err, esize, "%s gets a new ext2 filesystem "
			    "or a new size in this queue, and the size of its "
			    "data is not known until then: make it smaller in "
			    "a new queue", who);
		if (!grow && fs->size >= fs->free &&
		    fs->size - fs->free > len * d->secsize) {
			dt_human(fs->size - fs->free, hs, sizeof(hs));
			return fail(err, esize, "%s holds %s of data: it cannot "
			    "be smaller than that", who, hs);
		}
		return 0;
	case DT_FS_FAT12:
	case DT_FS_FAT16:
	case DT_FS_FAT32:
		return fail(err, esize, "%s holds %s: no tool resizes FAT", who,
		    dt_fs_name(fs->kind));
	default:
		return fail(err, esize, "%s holds %s: disktool resizes FFS "
		    "(larger only), ext2 and swap", who, dt_fs_name(fs->kind));
	}
}

/*
 * The OpenBSD area of the label; c, when it holds nothing, covers the
 * whole disk again (a disk that has grown keeps the old size in c).
 */
static int
c_stale(const struct dt_disk *d)
{
	const struct dt_part *c = &d->part['c' - 'a'];

	return d->haslabel && d->npart > 'c' - 'a' && c->letter == 'c' &&
	    c->off == 0 && c->size != d->nsect && c->fs.kind == DT_FS_NONE &&
	    c->use == 0;
}

static void
set_area(struct dt_disk *d, uint64_t start, uint64_t end)
{
	d->bstart = start;
	d->bend = end;
	if (c_stale(d))
		d->part['c' - 'a'].size = d->nsect;
}

static int
resize_part(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p;
	const char *why;
	uint64_t len;
	char who[8];

	if (get_part(d, op, &p, err, esize) == -1)
		return -1;
	if (p->origin == DT_FROM_OUTER)
		return fail(err, esize, "%c comes from %s %d: resize that "
		    "entry", p->letter, what(d->table),
		    d->outer[p->outer].index);
	if ((why = in_use(p, 1)) != NULL)
		return fail(err, esize, "%c %s", p->letter, why);
	if (p->issues & (DT_ISS_OUTSIDE | DT_ISS_PASTEND))
		return fail(err, esize, "%c is not inside the OpenBSD area",
		    p->letter);
	if (p->issues & DT_ISS_OVERLAP)
		return fail(err, esize, "%c overlaps %s", p->letter,
		    p->overlaps);
	snprintf(who, sizeof(who), "%c", p->letter);
	if (new_size(d, op, who, p->size, room_part(d, p), &len, err,
	    esize) == -1 || resizable(d, &p->fs, who, 0, len > p->size, len,
	    err, esize) == -1)
		return -1;
	op->fs_bytes = 0;
	if (p->fs.kind == DT_FS_FFS1 || p->fs.kind == DT_FS_FFS2) {
		/* growfs reads the fstype in the label. */
		if (p->fstype != FS_BSDFFS)
			return fail(err, esize, "%c has fstype %s in the "
			    "disklabel, and growfs grows 4.2BSD partitions "
			    "only: queue \"type %c fstype=4.2BSD\" first",
			    p->letter, dt_fstype_name(p->fstype), p->letter);
		if (growfs_fits(d, &p->fs, who, len, &op->fs_bytes, err,
		    esize) == -1)
			return -1;
		/* A next resize in the queue starts from what growfs makes. */
		p->fs.ffs_frags = op->fs_bytes / p->fs.ffs_fsize;
	}
	op->slot = op->letter - 'a';
	op->was_fs = p->fs.kind;
	op->was_len = p->size;
	op->off = p->off;
	op->len = len;
	p->size = len;
	if (!(p->plan & DT_PLAN_NEW))
		p->plan |= DT_PLAN_RESIZE;
	p->fs.have_space = 0;
	return 0;
}

static int
resize_outer(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_outer *o;
	struct dt_part *p, *q;
	uint64_t len, need = 0;
	char who[32];
	int i, k, grow, last = 0;

	if (get_outer(d, op, &i, err, esize) == -1)
		return -1;
	o = &d->outer[i];
	snprintf(who, sizeof(who), "%s %d", what(d->table), o->index);
	if (d->table == DT_TAB_MBR && o->mbrtype == 0xee)
		return fail(err, esize, "%s is the 0xEE entry of a hybrid MBR",
		    who);
	if (new_size(d, op, who, o->size, room_outer(d, i), &len, err,
	    esize) == -1)
		return -1;
	if (d->table == DT_TAB_MBR && o->start + len > 0xffffffffULL)
		return fail(err, esize, "%s", "an MBR entry must end before "
		    "sector 2^32");
	grow = len > o->size;
	op->slot = i;
	op->was_len = o->size;
	op->off = o->start;
	op->len = len;
	op->was_fs = DT_FS_NONE;
	if (o->openbsd) {
		/* Its letters and the label must stay inside it. */
		for (k = 0; d->haslabel && k < d->npart; k++) {
			q = &d->part[k];
			if (q->letter == 0 || q->letter == 'c' ||
			    q->origin != DT_OWN || q->off + q->size <= need)
				continue;
			need = q->off + q->size;
			last = q->letter;
		}
		if (d->haslabel && d->labelsect + 1 > need) {
			need = d->labelsect + 1;
			last = 0;
		}
		if (o->start + len < need) {
			if (last != 0)
				return fail(err, esize, "%c ends at sector %llu: "
				    "the OpenBSD partition needs %llu sectors "
				    "at least, or make %c smaller first", last,
				    (unsigned long long)(need - 1),
				    (unsigned long long)(need - o->start), last);
			return fail(err, esize, "the disklabel is in sector "
			    "%llu: the OpenBSD partition needs %llu sectors at "
			    "least", (unsigned long long)d->labelsect,
			    (unsigned long long)(need - o->start));
		}
		o->size = len;
		if (d->haslabel)
			set_area(d, d->bstart, o->start + len);
		else {
			d->bstart = o->start;
			d->bend = o->start + len;
		}
	} else {
		if (outer_free(d, i, "resize", err, esize) == -1 ||
		    resizable(d, &d->outerfs[i], who, 1, grow, len, err,
		    esize) == -1 || (d->outerfs[i].kind != DT_FS_NONE &&
		    logical_device(d, i, err, esize) == -1))
			return -1;
		op->was_fs = d->outerfs[i].kind;
		p = outer_letter(d, i);
		if (op->was_fs == DT_FS_EXT2 && !grow && d->haslabel &&
		    p == NULL)
			return fail(err, esize, "%s has no letter in the "
			    "disklabel, and resize2fs needs one before the entry "
			    "gets smaller: queue \"check %s%d\" first, which "
			    "adds one", who, d->table == DT_TAB_GPT ? "gpt" :
			    "mbr", o->index);
		o->size = len;
		if (p != NULL)
			p->size = len;
		d->outerfs[i].have_space = 0;
		if (op->was_fs == DT_FS_EXT2)
			give_letter(d, i, DT_FS_EXT2, op);
	}
	if (!(o->plan & DT_PLAN_NEW))
		o->plan |= DT_PLAN_RESIZE;
	return 0;
}

/*
 * The most that a letter (or entry, when letter is 0) can be, for the
 * screen; 0 when there is no such partition.
 */
uint64_t
dt_resize_room(const struct dt_disk *d, int letter, int entry)
{
	int i;

	if (letter != 0) {
		i = letter - 'a';
		if (!d->haslabel || i < 0 || i >= d->npart ||
		    d->part[i].letter == 0)
			return 0;
		return room_part(d, &d->part[i]);
	}
	return (i = find_outer(d, entry)) == -1 ? 0 : room_outer(d, i);
}

/* Takes a warning from reading out of the preview: the queue fixes it. */
static void
drop_warning(struct dt_disk *d, const char *start)
{
	int i, k;

	for (i = 0; i < d->nwarn_read; i++)
		if (strncmp(d->warn[i], start, strlen(start)) == 0) {
			for (k = i; k + 1 < d->nwarn; k++)
				memcpy(d->warn[k], d->warn[k + 1],
				    sizeof(d->warn[k]));
			d->nwarn--;
			d->nwarn_read--;
			i--;
		}
}

/*
 * gpt-fix-end: the backup GPT goes to the last sector, and the usable
 * sectors to the end (a disk that has grown).
 */
static int
op_fixend(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	uint64_t ent, last;
	int i;

	if (d->table != DT_TAB_GPT)
		return fail(err, esize, "%s", "the disk has no GPT");
	ent = ((uint64_t)(d->gpt_nent ? d->gpt_nent : DT_GPT_NENT) *
	    (d->gpt_entsize ? d->gpt_entsize : DT_GPT_ENTSIZE) + d->secsize -
	    1) / d->secsize;
	if (d->nsect < ent + 3 || d->nsect - 2 - ent < d->gpt_first)
		return fail(err, esize, "%s", "the disk is too small for its "
		    "GPT");
	last = d->nsect - 2 - ent;
	if (d->gpt_alt == d->nsect - 1 && d->gpt_last == last)
		return fail(err, esize, "%s", "the backup GPT is at the end of "
		    "the disk already");
	for (i = 0; i < d->nouter; i++)
		if (d->outer[i].start + d->outer[i].size > last + 1)
			return fail(err, esize, "GPT entry %d ends after sector "
			    "%llu, the last usable sector of a GPT at the end "
			    "of this disk", d->outer[i].index,
			    (unsigned long long)last);
	op->was_len = d->gpt_alt;
	d->gpt_alt = d->nsect - 1;
	d->gpt_last = last;
	drop_warning(d, "the backup GPT header is at sector ");
	return 0;
}

/*
 * area: the OpenBSD area of the disklabel (boundstart and boundend).
 * end is the first sector after it, as in the label; "max" is the end of
 * the OpenBSD partition, or of the disk when there is no table.
 */
static int
op_area(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	const struct dt_part *q;
	uint64_t lo, hi, start = d->bstart, end = d->bend;
	int k;

	if (!d->haslabel)
		return fail(err, esize, "%s", "the disk has no disklabel: the "
		    "OpenBSD area is part of it");
	if (d->obsd >= 0) {
		lo = d->outer[d->obsd].start;
		hi = lo + d->outer[d->obsd].size;
	} else if (d->table == DT_TAB_NONE) {
		lo = 0;
		hi = d->nsect;
	} else
		return fail(err, esize, "the %s has no OpenBSD partition",
		    what(d->table));
	if (strcmp(op->start, "min") == 0)
		start = lo;
	else if (op->start[0] != '\0' && parse_amount(op->start, d, 0, 0,
	    &start, err, esize) == -1)
		return -1;
	if (strcmp(op->end, "max") == 0)
		end = hi;
	else if (op->end[0] != '\0' && parse_amount(op->end, d, 0, 0, &end,
	    err, esize) == -1)
		return -1;
	if (start >= end)
		return fail(err, esize, "%s", "the area must start before its "
		    "end");
	if (start < lo || end > hi)
		return fail(err, esize, "the OpenBSD area must be inside %s, "
		    "sectors %llu to %llu (end=%llu at most)", d->obsd >= 0 ?
		    "the OpenBSD partition" : "the disk", (unsigned long long)lo,
		    (unsigned long long)(hi - 1), (unsigned long long)hi);
	for (k = 0; k < d->npart; k++) {
		q = &d->part[k];
		if (q->letter == 0 || q->letter == 'c' || q->origin != DT_OWN)
			continue;
		if (q->off < start || q->off + q->size > end)
			return fail(err, esize, "%c (sectors %llu to %llu) would "
			    "not be inside the area", q->letter,
			    (unsigned long long)q->off,
			    (unsigned long long)(q->off + q->size - 1));
	}
	if (start == d->bstart && end == d->bend && !c_stale(d))
		return fail(err, esize, "the OpenBSD area is %llu to %llu "
		    "already", (unsigned long long)start,
		    (unsigned long long)end);
	set_area(d, start, end);
	op->off = start;
	op->len = end - start;
	return 0;
}

/* Move and copy (plan, 5.3). */

/* The filesystems that Apply checks before and after a move or copy. */
int
dt_checked_fs(int kind)
{
	switch (kind) {
	case DT_FS_FFS1:
	case DT_FS_FFS2:
	case DT_FS_FAT12:
	case DT_FS_FAT16:
	case DT_FS_FAT32:
	case DT_FS_EXT2:
		return 1;
	default:
		return 0;
	}
}

/* The chunk of a move or copy, in sectors: 1 MiB. */
uint64_t
dt_move_chunk(uint32_t secsize)
{
	uint64_t c = 1024 * 1024 / secsize;
#ifdef DT_TEST
	const char *e = getenv("DISKTOOL_CHUNK");	/* bytes */

	if (e != NULL && strtoull(e, NULL, 10) >= secsize)
		c = strtoull(e, NULL, 10) / secsize;
#endif
	return c > 0 ? c : 1;
}

static int
lies_on(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen)
{
	return alen > 0 && blen > 0 && a < b + blen && b < a + alen;
}

/*
 * Does the disklabel sector stop the data of kind in sectors off to
 * off + len - 1 from moving? Not when it is in the first 8K of an FFS,
 * which FFS leaves alone, as newfs does (the usual a of OpenBSD): the move
 * never writes the label sector, and the copy of it is zeros.
 */
static int
holds_label(const struct dt_disk *d, uint64_t off, uint64_t len, int kind)
{
	if (!d->haslabel || d->labelsect < off || d->labelsect >= off + len)
		return 0;
	return !((kind == DT_FS_FFS1 || kind == DT_FS_FFS2) &&
	    (d->labelsect - off) * d->secsize < 8192);
}

/*
 * The tables of a move: what moves gets the start dst. A letter of an
 * entry follows it. Apply also uses this when it finishes a move that was
 * stopped, with no look at the data, which is half moved.
 */
int
dt_move_tables(struct dt_disk *d, int letter, int entry, uint64_t dst,
    char *err, size_t esize)
{
	struct dt_part *p;
	int i;

	if (letter != 0) {
		if ((p = find_part(d, letter)) == NULL)
			return fail(err, esize, "there is no partition %c",
			    letter);
		p->off = dst;
		if (!(p->plan & DT_PLAN_NEW))
			p->plan |= DT_PLAN_MOVE;
		if (c_stale(d))
			d->part['c' - 'a'].size = d->nsect;
		return 0;
	}
	if ((i = find_outer(d, entry)) == -1)
		return fail(err, esize, "there is no %s entry %d",
		    what(d->table), entry);
	if (d->outer[i].openbsd && d->haslabel && d->outer[i].start != dst) {
		dt_move_area(d, d->outer[i].start, dst);
		d->labelsect = dst + DOS_LABELSECTOR;
	}
	if ((p = outer_letter(d, i)) != NULL) {
		p->off = dst;
		if (c_stale(d))
			d->part['c' - 'a'].size = d->nsect;
	}
	d->outer[i].start = dst;
	if (!(d->outer[i].plan & DT_PLAN_NEW))
		d->outer[i].plan |= DT_PLAN_MOVE;
	if (dt_logical(d, i))
		return dt_logical_fix(d, err, esize);
	return 0;
}

/*
 * The disklabel of a move of the OpenBSD entry from sector from to sector
 * to: the area and each own letter move by as much. c and the letters of
 * other entries stay. Resume uses this alone when the entry shows the new
 * place and the disklabel the old one (the kernel reads the label there
 * already).
 */
void
dt_move_area(struct dt_disk *d, uint64_t from, uint64_t to)
{
	struct dt_part *p;
	int k;

	for (k = 0; k < d->npart; k++) {
		p = &d->part[k];
		if (!dt_own_letter(p))
			continue;
		p->off = p->off - from + to;
		if (!(p->plan & DT_PLAN_NEW))
			p->plan |= DT_PLAN_MOVE;
	}
	d->bstart = d->bstart - from + to;
	d->bend = d->bend - from + to;
	if (c_stale(d))
		d->part['c' - 'a'].size = d->nsect;
}

static int
move_part(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p, *q;
	const char *why;
	uint64_t at, end;
	int k;

	if (get_part(d, op, &p, err, esize) == -1)
		return -1;
	if (p->origin == DT_FROM_OUTER)
		return fail(err, esize, "%c comes from %s %d: move that entry",
		    p->letter, what(d->table), d->outer[p->outer].index);
	if ((why = in_use(p, 1)) != NULL)
		return fail(err, esize, "%c %s", p->letter, why);
	if (p->issues & (DT_ISS_OUTSIDE | DT_ISS_PASTEND))
		return fail(err, esize, "%c is not inside the OpenBSD area",
		    p->letter);
	if (p->issues & DT_ISS_OVERLAP)
		return fail(err, esize, "%c overlaps %s", p->letter,
		    p->overlaps);
	if (parse_amount(op->at, d, 0, 0, &at, err, esize) == -1)
		return -1;
	if (at == p->off)
		return fail(err, esize, "%c starts at sector %llu already",
		    p->letter, (unsigned long long)at);
	end = d->bend < d->nsect ? d->bend : d->nsect;
	if (at < d->bstart || at > end || p->size > end - at)
		return fail(err, esize, "%c (%llu sectors) does not fit at "
		    "sector %llu: the OpenBSD area is sectors %llu to %llu",
		    p->letter, (unsigned long long)p->size,
		    (unsigned long long)at, (unsigned long long)d->bstart,
		    (unsigned long long)(end - 1));
	for (k = 0; k < d->npart; k++) {
		q = &d->part[k];
		if (q == p || q->letter == 0 || q->letter == 'c' ||
		    q->origin == DT_STALE)
			continue;
		if (lies_on(at, p->size, q->off, q->size))
			return fail(err, esize, "at sector %llu, %c would lie "
			    "on %c (sectors %llu to %llu)",
			    (unsigned long long)at, p->letter, q->letter,
			    (unsigned long long)q->off,
			    (unsigned long long)(q->off + q->size - 1));
	}
	if (!(p->fstype == FS_SWAP && p->fs.kind == DT_FS_NONE) &&
	    (holds_label(d, p->off, p->size, p->fs.kind) ||
	    holds_label(d, at, p->size, p->fs.kind)))
		return fail(err, esize, "the disklabel is in sector %llu: "
		    "disktool moves no data from it or over it, but for the "
		    "first 8K of FFS", (unsigned long long)d->labelsect);
	if (p->fs.kind != DT_FS_NONE && p->fs.problem[0] != '\0')
		return fail(err, esize, "the %s filesystem on %c: %s: disktool "
		    "does not move it", dt_fs_name(p->fs.kind), p->letter,
		    p->fs.problem);
	op->slot = op->letter - 'a';
	op->was_off = p->off;
	op->off = at;
	op->len = p->size;
	op->was_fs = p->fs.kind;
	op->was_fstype = p->fstype;
	return dt_move_tables(d, op->letter, 0, at, err, esize);
}

/* A letter of the disklabel's own, which moves with the OpenBSD entry. */
int
dt_own_letter(const struct dt_part *p)
{
	return p->letter != 0 && p->letter != 'c' && p->origin == DT_OWN;
}

/*
 * Can the OpenBSD entry i move, with its disklabel and its letters (D32)?
 * Nothing of the disk can be in use. *end: the end of what moves, from the
 * start of the entry (sector 0 holds biosboot) to the end of the last
 * letter.
 */
static int
openbsd_movable(struct dt_disk *d, int i, const char *who, uint64_t *end,
    char *err, size_t esize)
{
	struct dt_outer *o = &d->outer[i];
	struct dt_part *p;
	const char *why;
	int k;

	if (!d->haslabel || d->labelsect != o->start + DOS_LABELSECTOR)
		return fail(err, esize, "%s holds no disklabel: disktool moves "
		    "the OpenBSD partition with its disklabel only", who);
	if (d->newlabel || d->labelback)
		return fail(err, esize, "the disklabel of %s is new in this "
		    "queue: apply the queue first", who);
	*end = d->labelsect + 1;
	for (k = 0; k < d->npart; k++) {
		p = &d->part[k];
		if (p->letter == 0)
			continue;
		if ((why = in_use(p, dt_own_letter(p))) != NULL)
			return fail(err, esize, "%c %s: nothing of the disk can "
			    "be in use when the OpenBSD partition moves",
			    p->letter, why);
		if (p->letter == 'c' && p->fs.kind != DT_FS_NONE)
			return fail(err, esize, "c holds a %s filesystem: its "
			    "data is all over the disk, and would not move",
			    dt_fs_name(p->fs.kind));
		if (p->letter == 'c' || p->origin == DT_FROM_OUTER)
			continue;
		if (p->origin == DT_STALE)
			return fail(err, esize, "%c is stale (%s): delete it "
			    "first", p->letter, d->table == DT_TAB_NONE ?
			    "outside the OpenBSD area" : "no entry of the table");
		if (p->issues & (DT_ISS_OUTSIDE | DT_ISS_PASTEND))
			return fail(err, esize, "%c is not inside the OpenBSD "
			    "area: fix the disklabel first", p->letter);
		if (p->issues & DT_ISS_OVERLAP)
			return fail(err, esize, "%c overlaps %s: fix the "
			    "disklabel first", p->letter, p->overlaps);
		if (p->fs.kind != DT_FS_NONE && p->fs.problem[0] != '\0')
			return fail(err, esize, "the %s filesystem on %c: %s: "
			    "disktool does not move it", dt_fs_name(p->fs.kind),
			    p->letter, p->fs.problem);
		if (p->off + p->size > *end)
			*end = p->off + p->size;
	}
	return 0;
}

static int
move_outer(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_outer *o, *q;
	struct dt_fs *fs;
	uint64_t at, lo, hi, end = 0;
	char who[32];
	int i, k;

	if (get_outer(d, op, &i, err, esize) == -1)
		return -1;
	o = &d->outer[i];
	fs = &d->outerfs[i];
	snprintf(who, sizeof(who), "%s %d", what(d->table), o->index);
	if (o->openbsd && openbsd_movable(d, i, who, &end, err, esize) == -1)
		return -1;
	if (d->table == DT_TAB_MBR && o->mbrtype == 0xee)
		return fail(err, esize, "%s is the 0xEE entry of a hybrid MBR",
		    who);
	if (outer_free(d, i, "move", err, esize) == -1)
		return -1;
	if (parse_amount(op->at, d, 0, 0, &at, err, esize) == -1)
		return -1;
	if (at == o->start)
		return fail(err, esize, "%s starts at sector %llu already", who,
		    (unsigned long long)at);
	if (dt_logical(d, i)) {
		dt_logical_room(d, i, &lo, &hi);
		if (at < lo || at > hi || o->size > hi - at)
			return fail(err, esize, "%s (%llu sectors) does not fit "
			    "at sector %llu: a logical entry stays between the "
			    "entries next to it, in sectors %llu to %llu", who,
			    (unsigned long long)o->size, (unsigned long long)at,
			    (unsigned long long)lo,
			    (unsigned long long)(hi - 1));
		if (d->outerfs[i].kind != DT_FS_NONE &&
		    logical_device(d, i, err, esize) == -1)
			return -1;
	} else if (d->table == DT_TAB_GPT) {
		lo = d->gpt_first;
		hi = d->gpt_last + 1;
	} else {
		lo = 1;
		hi = 0xffffffffULL;
	}
	if (hi > d->nsect)
		hi = d->nsect;
	if (at < lo || at > hi || o->size > hi - at)
		return fail(err, esize, "%s (%llu sectors) does not fit at "
		    "sector %llu: the entries can use sectors %llu to %llu",
		    who, (unsigned long long)o->size, (unsigned long long)at,
		    (unsigned long long)lo, (unsigned long long)(hi - 1));
	for (k = 0; !dt_logical(d, i) && k < d->nouter; k++) {
		q = &d->outer[k];
		if (k == i || (d->table == DT_TAB_MBR && ((q->index >= 4 &&
		    !q->extended) || q->mbrtype == 0xee)))
			continue;
		if (lies_on(at, o->size, q->start, q->size))
			return fail(err, esize, "at sector %llu, %s would lie on "
			    "%s entry %d (sectors %llu to %llu)",
			    (unsigned long long)at, who, what(d->table),
			    q->index, (unsigned long long)q->start,
			    (unsigned long long)(q->start + q->size - 1));
	}
	if (fs->kind != DT_FS_NONE && fs->problem[0] != '\0')
		return fail(err, esize, "the %s filesystem on %s: %s: disktool "
		    "does not move it", dt_fs_name(fs->kind), who, fs->problem);
	if (dt_checked_fs(fs->kind) && d->haslabel &&
	    outer_letter(d, i) == NULL)
		return fail(err, esize, "%s has no letter in the disklabel, and "
		    "the checks before and after the move need one: queue "
		    "\"check %s%d\" first, which adds one", who,
		    d->table == DT_TAB_GPT ? "gpt" : "mbr", o->index);
	op->slot = i;
	op->was_off = o->start;
	op->off = at;
	op->len = o->openbsd ? end - o->start : o->size;
	op->was_fs = fs->kind;
	op->area = o->openbsd;
	op->bootagain = o->openbsd && d->biosboot;
	/* Its old EBR, which a move down writes data over: see move.c. */
	op->keepebr = dt_logical(d, i) && o->ebr >= at && o->ebr < at +
	    o->size ? o->ebr : 0;
	return dt_move_tables(d, 0, o->index, at, err, esize);
}

/*
 * For the screen: the free space around a letter (or an entry, when
 * letter is 0), with the partition itself: sectors *lo to *hi - 1.
 */
void
dt_move_room(const struct dt_disk *d, int letter, int entry, uint64_t *lo,
    uint64_t *hi)
{
	const struct dt_part *p, *q;
	const struct dt_outer *o, *e;
	uint64_t off, end;
	int i, k;

	*lo = *hi = 0;
	if (letter != 0) {
		i = letter - 'a';
		if (!d->haslabel || i < 0 || i >= d->npart ||
		    d->part[i].letter == 0)
			return;
		p = &d->part[i];
		off = p->off;
		end = p->off + p->size;
		*lo = d->bstart < off ? d->bstart : off;
		*hi = d->bend < d->nsect ? d->bend : d->nsect;
		for (k = 0; k < d->npart; k++) {
			q = &d->part[k];
			if (q == p || q->letter == 0 || q->letter == 'c' ||
			    q->origin == DT_STALE)
				continue;
			if (q->off + q->size <= off && q->off + q->size > *lo)
				*lo = q->off + q->size;
			if (q->off >= end && q->off < *hi)
				*hi = q->off;
		}
	} else {
		if ((i = find_outer(d, entry)) == -1)
			return;
		o = &d->outer[i];
		off = o->start;
		end = o->start + o->size;
		if (dt_logical(d, i)) {
			dt_logical_room(d, i, lo, hi);
			if (*hi < end)
				*hi = end;
			return;
		}
		*lo = d->table == DT_TAB_GPT ? d->gpt_first : 1;
		*hi = d->table == DT_TAB_GPT ? d->gpt_last + 1 : 0xffffffffULL;
		if (*hi > d->nsect)
			*hi = d->nsect;
		if (*lo > off)
			*lo = off;
		for (k = 0; k < d->nouter; k++) {
			e = &d->outer[k];
			if (k == i || (d->table == DT_TAB_MBR && ((e->index >= 4 &&
			    !e->extended) || e->mbrtype == 0xee)))
				continue;
			if (e->start + e->size <= off && e->start + e->size > *lo)
				*lo = e->start + e->size;
			if (e->start >= end && e->start < *hi)
				*hi = e->start;
		}
	}
	if (*hi < end)
		*hi = end;
}

/* A sector number, or a size with K, M, G or T, in sectors. */
int
dt_amount(const struct dt_disk *d, const char *s, uint64_t *out, char *err,
    size_t esize)
{
	return parse_amount(s, d, 0, 0, out, err, esize);
}

/*
 * The source of a copy on disk d, this disk or the other one: fills
 * op->src. Nothing in use is copied, and no swap.
 */
int
dt_copy_source(const struct dt_disk *cd, struct dt_op *op, char *err,
    size_t esize)
{
	struct dt_disk *d = (struct dt_disk *)(uintptr_t)cd; /* only read */
	struct dt_srcpart *sp = &op->src;
	const struct dt_part *p;
	const struct dt_outer *o;
	const char *why;
	int i;

	memset(sp, 0, sizeof(*sp));
	sp->entry = -1;
	dt_strlcpy(sp->disk, d->name, sizeof(sp->disk));
	sp->secsize = d->secsize;
	if (op->letter != 0) {
		if ((p = find_part(d, op->letter)) == NULL)
			return fail(err, esize, "there is no partition %c",
			    op->letter);
		if (p->letter == 'c')
			return fail(err, esize, "%s", "c is the whole disk: copy "
			    "its partitions one by one");
		if ((why = in_use(p, 1)) != NULL)
			return fail(err, esize, "%c %s", p->letter, why);
		if (p->issues & DT_ISS_PASTEND)
			return fail(err, esize, "%c goes past the end of the "
			    "disk", p->letter);
		snprintf(sp->name, sizeof(sp->name), "%c", p->letter);
		sp->letter = sp->dev = p->letter;
		sp->off = p->off;
		sp->len = p->size;
		sp->fstype = p->fstype;
		sp->fragblock = p->fragblock;
		sp->cpg = p->cpg;
		sp->fs = p->fs;
	} else {
		if (get_outer(d, op, &i, err, esize) == -1)
			return -1;
		o = &d->outer[i];
		snprintf(sp->name, sizeof(sp->name), "%s%d", d->table ==
		    DT_TAB_GPT ? "gpt" : "mbr", o->index);
		if (o->openbsd)
			return fail(err, esize, "%s is the OpenBSD partition: "
			    "copy its letters one by one", sp->name);
		if (d->table == DT_TAB_MBR && o->mbrtype == 0xee)
			return fail(err, esize, "%s is the 0xEE entry of a "
			    "hybrid MBR", sp->name);
		if (outer_free(d, i, "copy", err, esize) == -1)
			return -1;
		p = outer_letter(d, i);
		sp->entry = o->index;
		sp->table = d->table;
		sp->dev = p != NULL ? p->letter : 0;
		sp->off = o->start;
		sp->len = o->size;
		sp->fstype = p != NULL ? p->fstype : outer_fstype(d, o);
		sp->mbrtype = o->mbrtype;
		dt_strlcpy(sp->type, o->type, sizeof(sp->type));
		sp->fs = d->outerfs[i];
		if (dt_checked_fs(sp->fs.kind) && d->haslabel && p == NULL)
			return fail(err, esize, "%s has no letter in the "
			    "disklabel, and the check before the copy needs one: "
			    "queue \"check %s\" first, which adds one",
			    sp->name, sp->name);
	}
	if (sp->fs.kind != DT_FS_NONE && sp->fs.problem[0] != '\0')
		return fail(err, esize, "the %s filesystem on %s: %s: disktool "
		    "does not copy it", dt_fs_name(sp->fs.kind), sp->name,
		    sp->fs.problem);
	if (sp->fstype == FS_SWAP && sp->fs.kind == DT_FS_NONE)
		return fail(err, esize, "%s is swap: it holds no data to copy",
		    sp->name);
	if (holds_label(d, sp->off, sp->len, sp->fs.kind))
		return fail(err, esize, "the disklabel is in sector %llu, inside "
		    "%s: disktool copies no data from it, but for the first 8K "
		    "of FFS", (unsigned long long)d->labelsect, sp->name);
	sp->label = d->haslabel ? d->labelsect : UINT64_MAX;
	return 0;
}

/* A copy: a new partition of the same size, with the data. */
static int
op_copy(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_srcpart *sp = &op->src;
	struct dt_part *p;
	struct dt_outer *o;
	struct dt_op sub;
	struct dt_free fr[DT_MAXFREE];
	uint64_t off, len;
	uint8_t mbr = 0;
	char guid[40] = "", who[16];
	int i, nfr, openbsd = 0, kind;

	if (op->from[0] == '\0') {
		if (dt_copy_source(d, op, err, esize) == -1)
			return -1;
	} else if (sp->len == 0)
		return fail(err, esize, "%s is not open: a copy from it needs "
		    "it", op->from);
	if (sp->secsize != d->secsize)
		return fail(err, esize, "%s has sectors of %u bytes, and %s of "
		    "%u: disktool copies between disks with the same sector "
		    "size", sp->disk, sp->secsize, d->name, d->secsize);
	kind = sp->fs.kind;
	memset(&sub, 0, sizeof(sub));
	sub.kind = DT_OP_CREATE;
	sub.entry = op->to_entry;
	sub.table = op->to_table;
	snprintf(sub.size, sizeof(sub.size), "%llu",
	    (unsigned long long)sp->len);
	dt_strlcpy(sub.at, op->at, sizeof(sub.at));

	if (op->to_letter != 0) {
		i = op->to_letter - 'a';
		if (op->to_letter == 'c')
			return fail(err, esize, "%s", "c is the whole disk: it is "
			    "always there");
		if (find_part(d, op->to_letter) != NULL)
			return fail(err, esize, "partition %c exists: delete it "
			    "first", op->to_letter);
		if (label_waits(d, err, esize) == -1)
			return -1;
		if (!d->haslabel) {
			if (d->obsd >= 0)
				new_label(d, d->outer[d->obsd].start,
				    d->outer[d->obsd].start +
				    d->outer[d->obsd].size);
			else if (d->table == DT_TAB_NONE)
				new_label(d, 0, d->nsect);
			else
				return fail(err, esize, "the %s has no OpenBSD "
				    "partition: make one first (type=openbsd)",
				    what(d->table));
		}
		if (place(d, d->lfree, d->nlfree, &sub, writes_start(kind) ?
		    d->labelsect : UINT64_MAX, &off, &len, err,
		    esize) == -1 || label_inside(d, kind, op->to_letter, off,
		    len, err, esize) == -1)
			return -1;
		if (holds_label(d, off, len, kind))
			return fail(err, esize, "the disklabel is in sector "
			    "%llu: start %c after it", (unsigned long long)
			    d->labelsect, op->to_letter);
		p = &d->part[i];
		memset(p, 0, sizeof(*p));
		p->letter = op->to_letter;
		p->off = off;
		p->size = len;
		if (sp->letter != 0) {
			p->fstype = sp->fstype;
			p->fragblock = sp->fragblock;
			p->cpg = sp->cpg;
		} else if (fs_fstype(kind) != -1)
			p->fstype = (uint8_t)fs_fstype(kind);
		else
			p->fstype = sp->fstype != 0 ? sp->fstype : FS_OTHER;
		ffs_fields(p);
		p->outer = -1;
		p->plan = DT_PLAN_NEW | DT_PLAN_COPY;
		p->fs = sp->fs;
		if (i >= d->npart)
			d->npart = i + 1;
		op->slot = i;
	} else {
		if (get_outer(d, &sub, &i, err, esize) == -1)
			return -1;
		snprintf(who, sizeof(who), "%s%d", d->table == DT_TAB_GPT ?
		    "gpt" : "mbr", op->to_entry);
		if (find_outer(d, op->to_entry) != -1)
			return fail(err, esize, "%s entry %d exists: delete it "
			    "first", what(d->table), op->to_entry);
		if (op->to_entry > (d->table == DT_TAB_GPT ? 127 : 3))
			return fail(err, esize, "%s entries are %s",
			    what(d->table), d->table == DT_TAB_GPT ?
			    "gpt0 to gpt127" : "mbr0 to mbr3");
		if (d->nouter >= DT_MAXOUTER)
			return fail(err, esize, "%s", "too many entries");
		if (kind == DT_FS_FFS1 || kind == DT_FS_FFS2)
			return fail(err, esize, "%s holds %s: FFS goes in the "
			    "disklabel, so copy it to a letter", sp->name,
			    dt_fs_name(kind));
		if (op->type[0] != '\0') {
			if (parse_type(d, op->type, &mbr, guid, sizeof(guid),
			    &openbsd, err, esize) == -1)
				return -1;
			if (openbsd)
				return fail(err, esize, "%s", "a copy cannot be "
				    "the OpenBSD partition");
		} else if (sp->entry >= 0 && sp->table == d->table) {
			mbr = sp->mbrtype;
			dt_strlcpy(guid, sp->type, sizeof(guid));
		} else
			return fail(err, esize, "a copy of %s to %s needs type=, "
			    "the type of the new entry", sp->name, who);
		nfr = frees(d, 0, fr);
		if (place(d, fr, nfr, &sub, UINT64_MAX, &off, &len,
		    err,
		    esize) == -1)
			return -1;
		if (d->table == DT_TAB_MBR && off + len > 0xffffffffULL)
			return fail(err, esize, "%s", "an MBR entry must end "
			    "before sector 2^32");
		o = &d->outer[d->nouter];
		memset(o, 0, sizeof(*o));
		o->index = op->to_entry;
		o->start = off;
		o->size = len;
		o->plan = DT_PLAN_NEW | DT_PLAN_COPY;
		if (d->table == DT_TAB_MBR)
			o->mbrtype = mbr;
		else
			dt_strlcpy(o->type, guid, sizeof(o->type));
		d->outerfs[d->nouter] = sp->fs;
		op->slot = d->nouter;
		d->nouter++;
		if (dt_checked_fs(kind)) {
			dt_disk_check(d);
			give_letter(d, op->slot, kind, op);
		}
	}
	op->off = off;
	op->len = len;
	op->was_fs = kind;
	return 0;
}

/* softraid (Phase 8). */

static const char *
base(const char *path)
{
	const char *s = strrchr(path, '/');

	return s != NULL && s[1] != '\0' ? s + 1 : path;
}

/* Is chunk i of op on another disk than the disk named name? */
int
dt_sr_other(const struct dt_op *op, int i, const char *name)
{
	return op->chunk[i].disk[0] != '\0' &&
	    strcmp(op->chunk[i].disk, name) != 0;
}

/*
 * Fills chunk r (its letter is set) from disk d: the place, fstype, use
 * and softraid metadata of the partition.
 */
int
dt_chunk_fill(const struct dt_disk *d, struct dt_chunkref *r, char *err,
    size_t esize)
{
	const struct dt_part *p;
	int k = r->letter - 'a';

	if (k < 0 || k >= d->npart || d->part[k].letter == 0)
		return fail(err, esize, "there is no partition %c", r->letter);
	p = &d->part[k];
	if (p->letter == 'c')
		return fail(err, esize, "%s", "c is the whole disk: a softraid "
		    "chunk is a partition of fstype RAID");
	r->off = p->off;
	r->len = p->size;
	r->secsize = d->secsize;
	r->fstype = p->fstype;
	r->use = p->use;
	if (p->plan & (DT_PLAN_SOFTRAID | DT_PLAN_ATTACH))
		r->use |= DT_USE_RAID;
	dt_strlcpy(r->srdev, p->srdev, sizeof(r->srdev));
	r->srvalid = p->sr.valid;
	r->srlevel = p->sr.level;
	r->srnchunk = p->sr.nchunk;
	r->srchunkid = p->sr.chunkid;
	dt_strlcpy(r->sruuid, p->sr.uuid, sizeof(r->sruuid));
	dt_strlcpy(r->srproblem, p->sr.problem, sizeof(r->srproblem));
	return 0;
}

/* Chunk r of a queue on disk d: "sd2a", or "other.img:a" in an image. */
static void
chunk_name(const struct dt_disk *d, const struct dt_chunkref *r, char *buf,
    size_t size)
{
	const char *disk = r->disk[0] != '\0' ? r->disk : d->name;

	if (d->image)
		snprintf(buf, size, "%s:%c", base(disk), r->letter);
	else
		snprintf(buf, size, "%s%c", disk, r->letter);
}

/*
 * The chunks of op: chunk 0 is its target on d; a chunk with no disk is
 * on d too, the others were filled by dt_queue_add. Each must be RAID,
 * and named once.
 */
static int
sr_chunks(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_chunkref *r;
	char name[300], other[300];
	int i, j;

	for (i = 0; i < op->nchunk; i++) {
		r = &op->chunk[i];
		if (i == 0 || !dt_sr_other(op, i, d->name)) {
			r->disk[0] = '\0';
			if (dt_chunk_fill(d, r, err, esize) == -1)
				return -1;
		}
		chunk_name(d, r, name, sizeof(name));
		if (r->fstype != FS_RAID)
			return fail(err, esize, "%s has fstype %s: a softraid "
			    "chunk needs fstype RAID (queue type %c fstype=RAID "
			    "first, on its disk)", name, dt_fstype_name(r->fstype),
			    r->letter);
		for (j = 0; j < i; j++) {
			chunk_name(d, &op->chunk[j], other, sizeof(other));
			if (strcmp(name, other) == 0)
				return fail(err, esize, "%s is named twice", name);
		}
	}
	return 0;
}

/* passfile= is for CRYPTO only. */
static int
sr_passfile(const struct dt_op *op, int level, char *err, size_t esize)
{
	if (op->passfile[0] != '\0' && level != 'C')
		return fail(err, esize, "%s", "passfile= is for a CRYPTO volume");
	return 0;
}

/* Marks the chunks of op on d with plan. */
static void
sr_mark(struct dt_disk *d, const struct dt_op *op, int plan)
{
	int i;

	for (i = 0; i < op->nchunk; i++)
		if (op->chunk[i].disk[0] == '\0')
			d->part[op->chunk[i].letter - 'a'].plan |= plan;
}

/*
 * softraid a level=raid1 with=sd2:a, softraid a level=crypto: a new
 * volume on chunks that are not in use. Old metadata goes (S8d). The size
 * of the volume (op->fs_bytes) is that of the smallest chunk, less the
 * metadata.
 */
static int
op_softraid(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_chunkref *r;
	const char *why;
	char name[300];
	uint64_t min = UINT64_MAX, bytes;
	int i;

	if (op->level == 'C' && op->nchunk != 1)
		return fail(err, esize, "%s", "a CRYPTO volume has one chunk: "
		    "with= is for RAID 1");
	if (op->level == 1 && op->nchunk < 2)
		return fail(err, esize, "%s", "a RAID 1 volume needs two chunks "
		    "or more: give the others with with=, such as with=sd2:a");
	if (sr_passfile(op, op->level, err, esize) == -1 ||
	    sr_chunks(d, op, err, esize) == -1)
		return -1;
	for (i = 0; i < op->nchunk; i++) {
		r = &op->chunk[i];
		chunk_name(d, r, name, sizeof(name));
		if (r->disk[0] == '\0' && (why = in_use(&d->part[r->letter -
		    'a'], 1)) != NULL)
			return fail(err, esize, "%s %s", name, why);
		if (r->disk[0] != '\0' && r->use != 0)
			return fail(err, esize, "%s is in use%s", name,
			    (r->use & DT_USE_RAID) ? ": it is a softraid chunk" :
			    "");
		bytes = r->len * r->secsize;
		if (bytes < min)
			min = bytes;
	}
	if (min < (uint64_t)(DT_SR_DATA + 2048) * 512)
		return fail(err, esize, "a chunk needs %u sectors of 512 bytes "
		    "at least: %u for the metadata, and 1M for the volume",
		    DT_SR_DATA + 2048, DT_SR_DATA);
	op->fs_bytes = min - (uint64_t)DT_SR_DATA * 512;
	op->slot = op->letter - 'a';
	sr_mark(d, op, DT_PLAN_SOFTRAID);
	return 0;
}

/*
 * attach a with=sd2:a: the volume of the metadata, again. The chunks must
 * be all the chunks of one volume, by its UUID.
 */
static int
op_attach(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_chunkref *r, *r0 = &op->chunk[0];
	const char *why;
	char name[300];
	int i, j;

	if (sr_chunks(d, op, err, esize) == -1)
		return -1;
	for (i = 0; i < op->nchunk; i++) {
		r = &op->chunk[i];
		chunk_name(d, r, name, sizeof(name));
		if (r->srdev[0] != '\0')
			return fail(err, esize, "%s is attached already, in %s",
			    name, r->srdev);
		if (r->disk[0] == '\0' && (why = in_use(&d->part[r->letter -
		    'a'], 1)) != NULL)
			return fail(err, esize, "%s %s", name, why);
		if (r->disk[0] != '\0' && r->use != 0)
			return fail(err, esize, "%s is in use", name);
		if (!r->srvalid)
			return fail(err, esize, "%s has no softraid metadata: "
			    "there is no volume to attach (softraid makes a new "
			    "one)", name);
		if (r->srproblem[0] != '\0')
			return fail(err, esize, "%s: %s", name, r->srproblem);
		if (strcmp(r->sruuid, r0->sruuid) != 0)
			return fail(err, esize, "%s is a chunk of another volume "
			    "than %c", name, op->letter);
		for (j = 0; j < i; j++)
			if (op->chunk[j].srchunkid == r->srchunkid)
				return fail(err, esize, "%s and %c are both chunk "
				    "%u of the volume", name, op->letter,
				    r->srchunkid + 1);
	}
	if (r0->srlevel != 0 && r0->srlevel != 1 && r0->srlevel != 5 &&
	    r0->srlevel != 'C' && r0->srlevel != 'c' && r0->srlevel != 0x1c)
		return fail(err, esize, "%c holds a softraid volume of %s, which "
		    "bioctl does not know", op->letter, dt_sr_level(r0->srlevel));
	if ((uint32_t)op->nchunk != r0->srnchunk)
		return fail(err, esize, "the %s volume of %c has %u chunks: give "
		    "them all, the others with with=", dt_sr_level(r0->srlevel),
		    op->letter, r0->srnchunk);
	if (sr_passfile(op, (int)r0->srlevel, err, esize) == -1)
		return -1;
	op->level = (int)r0->srlevel;
	op->slot = op->letter - 'a';
	sr_mark(d, op, DT_PLAN_ATTACH);
	return 0;
}

/*
 * detach a: bioctl -d of the volume of chunk a. Not while a partition of
 * the volume is mounted or is swap: bioctl detaches it all the same (S8c).
 */
static int
op_detach(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_part *p;
	int k;

	if ((p = find_part(d, op->letter)) == NULL)
		return fail(err, esize, "there is no partition %c", op->letter);
	if (p->plan & (DT_PLAN_SOFTRAID | DT_PLAN_ATTACH))
		return fail(err, esize, "%c gets its volume in this queue: "
		    "detach it in a new queue", op->letter);
	if (p->srdev[0] == '\0' || !(p->use & DT_USE_RAID))
		return fail(err, esize, "%c is not an attached softraid chunk",
		    op->letter);
	if (p->srbusy[0] != '\0')
		return fail(err, esize, "%s, the volume of %c, is in use (%s): "
		    "bioctl would detach it all the same", p->srdev,
		    op->letter, p->srbusy);
	dt_strlcpy(op->vdev, p->srdev, sizeof(op->vdev));
	/* Each chunk of the volume on this disk goes free. */
	for (k = 0; k < d->npart; k++)
		if (d->part[k].letter != 0 &&
		    strcmp(d->part[k].srdev, op->vdev) == 0) {
			d->part[k].use &= ~DT_USE_RAID;
			d->part[k].plan |= DT_PLAN_DETACH;
		}
	op->slot = op->letter - 'a';
	return 0;
}

static int
is_ext(int kind)
{
	return kind == DT_FS_EXT2 || kind == DT_FS_EXT3 || kind == DT_FS_EXT4;
}

static int
is_fat(int kind)
{
	return kind == DT_FS_FAT12 || kind == DT_FS_FAT16 ||
	    kind == DT_FS_FAT32;
}

/* The OpenBSD area of d, as a letter can be in it; 0: there is none. */
static int
area_of(const struct dt_disk *d, uint64_t *lo, uint64_t *hi)
{
	if (d->haslabel) {
		*lo = d->bstart;
		*hi = d->bend;
	} else if (d->obsd >= 0) {
		*lo = d->outer[d->obsd].start;
		*hi = *lo + d->outer[d->obsd].size;
	} else if (d->table == DT_TAB_NONE) {
		*lo = 0;
		*hi = d->nsect;
	} else
		return 0;
	return 1;
}

/*
 * recover (Phase 13): an entry or a letter at the place of a filesystem or
 * a disklabel that disktool find saw, of its type, with no format: the
 * data stays. Apply reads the place again before it writes (exec.c). A
 * recovered OpenBSD entry brings back the disklabel that is in it; the
 * model shows that after Apply.
 */
static int
op_recover(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_op c = *op;
	struct dt_part *p;
	struct dt_outer *o;
	uint64_t at, lo, hi;
	int kind = op->found;
	const char *what_fs = kind == DT_FS_LABEL_FOUND ? "disklabel" :
	    dt_fs_name(kind);

	c.kind = DT_OP_CREATE;
	c.fs = DT_FS_NONE;
	c.hasmount = c.hasvlabel = 0;
	c.mount[0] = c.vlabel[0] = '\0';
	c.active = c.bootable = -1;
	if (op->letter == 0 && d->table == DT_TAB_MBR && op->entry >= 4)
		return fail(err, esize, "%s", "recover writes MBR entries 0 to 3, "
		    "not logical entries");
	if (parse_amount(op->at, d, 0, 0, &at, err, esize) == -1)
		return -1;
	if (op->letter != 0) {
		if (area_of(d, &lo, &hi) && (at < lo || at >= hi))
			return fail(err, esize, "sector %llu is outside the "
			    "OpenBSD area (%llu to %llu): %s",
			    (unsigned long long)at, (unsigned long long)lo,
			    (unsigned long long)(hi - 1), is_ext(kind) ||
			    is_fat(kind) ? "recover it as an MBR or GPT entry" :
			    "recover the disklabel of its OpenBSD partition "
			    "first");
		c.fstype = is_ext(kind) ? FS_EXT2FS : is_fat(kind) ? FS_MSDOS :
		    FS_BSDFFS;
		if (create_part(d, &c, err, esize) == -1)
			return -1;
		if ((is_ext(kind) || is_fat(kind)) && d->labelsect >= c.off &&
		    d->labelsect < c.off + c.len)
			return fail(err, esize, "the disklabel is in sector "
			    "%llu, inside the %s: it was written over",
			    (unsigned long long)d->labelsect, what_fs);
		p = &d->part[c.slot];
		p->plan |= DT_PLAN_RECOVER;
		p->fs.kind = kind;
	} else {
		if (kind == DT_FS_LABEL_FOUND) {
			if (c.type[0] == '\0')
				dt_strlcpy(c.type, "openbsd", sizeof(c.type));
		} else if (c.type[0] == '\0') {
			if (d->table == DT_TAB_GPT)
				dt_strlcpy(c.type, is_fat(kind) ? "msdata" :
				    "linux", sizeof(c.type));
			else
				dt_strlcpy(c.type, kind == DT_FS_FAT12 ? "01" :
				    kind == DT_FS_FAT16 ? "0e" : kind ==
				    DT_FS_FAT32 ? "0c" : "83", sizeof(c.type));
		}
		if (create_outer(d, &c, err, esize) == -1)
			return -1;
		o = &d->outer[c.slot];
		o->plan |= DT_PLAN_RECOVER;
		if (kind == DT_FS_LABEL_FOUND) {
			if (!o->openbsd)
				return fail(err, esize, "%s", "found=disklabel "
				    "needs type=openbsd");
			d->labelback = 1;
		} else {
			if (o->openbsd)
				return fail(err, esize, "type=openbsd is for "
				    "found=disklabel; this is %s", what_fs);
			d->outerfs[c.slot].kind = kind;
			dt_disk_check(d);
			give_letter(d, c.slot, is_ext(kind) ? DT_FS_EXT2 :
			    DT_FS_FAT32, &c);
		}
	}
	op->slot = c.slot;
	op->off = c.off;
	op->len = c.len;
	op->added = c.added;
	return 0;
}

/* The first entry that is not in use, or -1. */
static int
free_entry(const struct dt_disk *d)
{
	int k, max = d->table == DT_TAB_GPT ? 128 : 4;

	for (k = 0; k < max; k++)
		if (find_outer(d, k) == -1)
			return k;
	return -1;
}

static int
free_letter(const struct dt_disk *d)
{
	static const char order[] = "abdefghijklmnop";
	const char *c;

	if (!d->haslabel)
		return 'a';
	for (c = order; *c != '\0'; c++)
		if (*c - 'a' >= d->npart || d->part[*c - 'a'].letter == 0)
			return *c;
	return 0;
}

/*
 * The lines of a queue that bring back find i of fd on d: one recover
 * line; for a GPT, init gpt and a line for each of its entries. Returns
 * the number of lines, or -1 with the reason in out[0].
 */
int
dt_recover_lines(const struct dt_disk *d, const struct dt_finds *fd, int i,
    char (*out)[DT_INFOLEN], int max)
{
	const struct dt_found *f = &fd->f[i];
	const struct dt_outer *o;
	const char *word;
	char type[48], name[64];
	uint64_t lo, hi;
	int n = 0, k, e, letter;

	if (max < 1)
		return -1;
	if (f->why[0] != '\0') {
		snprintf(out[0], DT_INFOLEN, "%s", f->why);
		return -1;
	}
	if (f->kind == DT_FOUND_GPT) {
		if (max < fd->ngpt + 1) {
			snprintf(out[0], DT_INFOLEN, "%s", "too many entries");
			return -1;
		}
		snprintf(out[n++], DT_INFOLEN, "init gpt");
		for (k = 0; k < fd->ngpt; k++) {
			o = &fd->gpt[k];
			type_word(DT_TAB_GPT, o->type, 0, type, sizeof(type));
			name[0] = '\0';
			if (o->name[0] != '\0' && strchr(o->name, '"') == NULL &&
			    strlen(o->name) < sizeof(name) - 9)
				snprintf(name, sizeof(name), " name=\"%s\"",
				    o->name);
			word = dt_found_word(fd->gptfs[k]);
			if (word != NULL && fd->gptfs[k] != DT_FS_FFS1 &&
			    fd->gptfs[k] != DT_FS_FFS2)
				snprintf(out[n++], DT_INFOLEN, "recover gpt%d "
				    "at=%llu size=%llu found=%s type=%s%s",
				    o->index, (unsigned long long)o->start,
				    (unsigned long long)o->size, word, type,
				    name);
			else
				snprintf(out[n++], DT_INFOLEN, "create gpt%d "
				    "at=%llu size=%llu type=%s%s", o->index,
				    (unsigned long long)o->start,
				    (unsigned long long)o->size, type, name);
		}
		return n;
	}
	word = f->kind == DT_FOUND_LABEL ? "disklabel" : dt_found_word(f->fs);
	if (word == NULL) {
		snprintf(out[0], DT_INFOLEN, "disktool does not recover %s",
		    dt_found_name(f));
		return -1;
	}
	if (f->kind == DT_FOUND_FS && area_of(d, &lo, &hi) &&
	    f->start >= lo && f->start + f->size <= hi) {
		if ((letter = free_letter(d)) == 0) {
			snprintf(out[0], DT_INFOLEN, "%s", "the disklabel has "
			    "no free letter");
			return -1;
		}
		snprintf(out[0], DT_INFOLEN, "recover %c at=%llu size=%llu "
		    "found=%s", letter, (unsigned long long)f->start,
		    (unsigned long long)f->size, word);
		return 1;
	}
	if (f->kind == DT_FOUND_FS && (f->fs == DT_FS_FFS1 ||
	    f->fs == DT_FS_FFS2)) {
		snprintf(out[0], DT_INFOLEN, "%s", "it is outside the OpenBSD "
		    "area: recover the disklabel of its OpenBSD partition "
		    "first");
		return -1;
	}
	if (d->table == DT_TAB_NONE) {
		snprintf(out[0], DT_INFOLEN, "%s", "the disk has no MBR or "
		    "GPT for its entry");
		return -1;
	}
	if ((e = free_entry(d)) == -1) {
		snprintf(out[0], DT_INFOLEN, "the %s has no free entry",
		    what(d->table));
		return -1;
	}
	snprintf(out[0], DT_INFOLEN, "recover %s%d at=%llu size=%llu found=%s",
	    d->table == DT_TAB_GPT ? "gpt" : "mbr", e,
	    (unsigned long long)f->start, (unsigned long long)f->size, word);
	return 1;
}

/*
 * Checks op against d and makes the change in d. On an error, d may be
 * half changed: apply to a copy. d is checked again at the end. When op
 * changes the label of a disk that has grown, c covers the whole disk
 * again: the kernel gives c that size when the label is written (by
 * Apply, or by newfs), and the read back must find what Apply wrote.
 */
int
dt_op_apply(struct dt_disk *d, struct dt_op *op, char *err, size_t esize)
{
	struct dt_disk *was;
	char why[128];
	int rc;

	if ((was = malloc(sizeof(*was))) == NULL)
		return fail(err, esize, "%s", "out of memory");
	*was = *d;
	switch (op->kind) {
	case DT_OP_INIT:
		rc = op_init(d, op, err, esize);
		break;
	case DT_OP_CREATE:
		rc = op->entry >= 0 ? create_outer(d, op, err, esize) :
		    create_part(d, op, err, esize);
		break;
	case DT_OP_DELETE:
		rc = op->entry >= 0 ? delete_outer(d, op, err, esize) :
		    delete_part(d, op, err, esize);
		break;
	case DT_OP_TYPE:
		rc = op_type(d, op, err, esize);
		break;
	case DT_OP_FLAGS:
		rc = op_flags(d, op, err, esize);
		break;
	case DT_OP_MOUNT:
		rc = op_mount(d, op, err, esize);
		break;
	case DT_OP_FORMAT:
		rc = op_format(d, op, err, esize);
		break;
	case DT_OP_CHECK:
		rc = op_check(d, op, err, esize);
		break;
	case DT_OP_RESIZE:
		rc = op->entry >= 0 ? resize_outer(d, op, err, esize) :
		    resize_part(d, op, err, esize);
		break;
	case DT_OP_FIXEND:
		rc = op_fixend(d, op, err, esize);
		break;
	case DT_OP_AREA:
		rc = op_area(d, op, err, esize);
		break;
	case DT_OP_MOVE:
		rc = op->entry >= 0 ? move_outer(d, op, err, esize) :
		    move_part(d, op, err, esize);
		break;
	case DT_OP_COPY:
		rc = op_copy(d, op, err, esize);
		break;
	case DT_OP_AUTO:
		rc = op_auto(d, op, err, esize);
		break;
	case DT_OP_INSTALLBOOT:
		rc = op_installboot(d, op, err, esize);
		break;
	case DT_OP_SOFTRAID:
		rc = op_softraid(d, op, err, esize);
		break;
	case DT_OP_ATTACH:
		rc = op_attach(d, op, err, esize);
		break;
	case DT_OP_DETACH:
		rc = op_detach(d, op, err, esize);
		break;
	case DT_OP_RELABEL:
		rc = op_relabel(d, op, err, esize);
		break;
	case DT_OP_UUID:
		rc = op_uuid(d, op, err, esize);
		break;
	case DT_OP_RECOVER:
		rc = op_recover(d, op, err, esize);
		break;
	case DT_OP_DUID:
		rc = op_duid(d, op, err, esize);
		break;
	default:
		rc = fail(err, esize, "%s", "unknown operation");
		break;
	}
	/* newfs writes the label too (fsize and bsize of its letter). */
	if (rc == 0 && c_stale(d) && was->haslabel &&
	    (!dt_label_equal(d, was, why, sizeof(why)) ||
	    (op->kind == DT_OP_FORMAT && op->letter != 0 &&
	    (op->fs == DT_FS_FFS1 || op->fs == DT_FS_FFS2))))
		d->part['c' - 'a'].size = d->nsect;
	free(was);
	dt_disk_check(d);
	return rc;
}

/* The queue. */

void
dt_queue_init(struct dt_queue *q, const struct dt_disk *base)
{
	memset(q, 0, sizeof(*q));
	q->base = base;
}

/*
 * Adds the operation of line to q, if it is right for preview, the model
 * after the queue; preview then shows it. Returns 1 when added, 0 for a
 * line with no operation, -1 on an error.
 */
int
dt_queue_add(struct dt_queue *q, const char *line, struct dt_disk *preview,
    char *err, size_t esize)
{
	const struct dt_disk *other;
	struct dt_disk *tmp;
	struct dt_op op;
	char why[256];
	int rc, i;

	if ((rc = dt_op_parse(line, &op, err, esize)) <= 0)
		return rc;
	/* A copy from another disk: its source is found now, once. */
	if (op.kind == DT_OP_COPY && strcmp(op.from, preview->name) == 0)
		op.from[0] = '\0';
	if (op.kind == DT_OP_COPY && op.from[0] != '\0') {
		if (q->find == NULL)
			return fail(err, esize, "%s: a copy from another disk "
			    "needs that disk open too", op.from);
		if (q->find(q->find_arg, op.from, &other, why,
		    sizeof(why)) == -1 || dt_copy_source(other, &op, why,
		    sizeof(why)) == -1)
			return fail(err, esize, "%s: %s", op.from, why);
	}
	/* The chunks of a softraid volume on other disks: found now. */
	for (i = 1; (op.kind == DT_OP_SOFTRAID || op.kind == DT_OP_ATTACH) &&
	    i < op.nchunk; i++) {
		if (!dt_sr_other(&op, i, preview->name)) {
			op.chunk[i].disk[0] = '\0';
			continue;
		}
		if (q->find == NULL)
			return fail(err, esize, "%s: a chunk on another disk "
			    "needs that disk open too", op.chunk[i].disk);
		if (q->find(q->find_arg, op.chunk[i].disk, &other, why,
		    sizeof(why)) == -1 || dt_chunk_fill(other, &op.chunk[i],
		    why, sizeof(why)) == -1)
			return fail(err, esize, "%s: %s", op.chunk[i].disk, why);
	}
	if (q->n >= DT_MAXOPS)
		return fail(err, esize, "the queue has %d operations at most",
		    DT_MAXOPS);
	if ((tmp = malloc(sizeof(*tmp))) == NULL)
		return fail(err, esize, "%s", "out of memory");
	*tmp = *preview;
	if (dt_op_apply(tmp, &op, err, esize) == -1) {
		free(tmp);
		return -1;
	}
	*preview = *tmp;
	free(tmp);
	q->op[q->n++] = op;
	return 1;
}

/* Makes preview again from the base and the queue (after an undo). */
int
dt_queue_preview(struct dt_queue *q, struct dt_disk *preview)
{
	char err[256];
	int i;

	*preview = *q->base;
	dt_disk_check(preview);
	for (i = 0; i < q->n; i++)
		if (dt_op_apply(preview, &q->op[i], err, sizeof(err)) == -1)
			return -1;
	return 0;
}

/*
 * Checks the queue again on base, the disk as read again (a refresh of
 * the screen): each operation is added again from its line, in order, as
 * when it was queued. The queue keeps the operations before the first one
 * that fails, and err says why that one failed. q then points at base,
 * and preview shows what is left. Returns the number of operations kept.
 */
int
dt_queue_replay(struct dt_queue *q, const struct dt_disk *base,
    struct dt_disk *preview, char *err, size_t esize)
{
	struct dt_op *old;
	int i, n = q->n;

	err[0] = '\0';
	if ((old = reallocarray(NULL, n > 0 ? n : 1, sizeof(*old))) == NULL) {
		fail(err, esize, "%s", "out of memory");
		return n;
	}
	memcpy(old, q->op, n * sizeof(*old));
	q->base = base;
	q->n = 0;
	*preview = *base;
	dt_disk_check(preview);
	for (i = 0; i < n; i++)
		if (dt_queue_add(q, old[i].text, preview, err, esize) != 1)
			break;
	free(old);
	return q->n;
}

/* Steps. */

static int step(char (*)[DT_INFOLEN], int, int, const char *, ...)
    __attribute__((__format__(__printf__, 4, 5)));

static int
step(char (*out)[DT_INFOLEN], int n, int max, const char *fmt, ...)
{
	va_list ap;

	if (n >= max)
		return n;
	va_start(ap, fmt);
	vsnprintf(out[n], DT_INFOLEN, fmt, ap);
	va_end(ap);
	return n + 1;
}

/*
 * The raw device of a letter, or of an entry: its letter in the label, or
 * the letter the kernel shows when there is no label.
 */
static void
rdev(const struct dt_disk *d, int letter, int entry, char *buf, size_t size)
{
	int i, k;

	for (i = 0; letter == 0 && i < d->nouter; i++)
		if (d->outer[i].index == entry)
			for (k = 0; k < d->npart; k++)
				if (d->part[k].letter != 0 &&
				    d->part[k].origin == DT_FROM_OUTER &&
				    d->part[k].outer == i)
					letter = d->part[k].letter;
	if (letter == 0)
		snprintf(buf, size, "<the letter that the kernel shows for %s "
		    "%d>", what(d->table), entry);
	else if (d->image)
		snprintf(buf, size, "%s:%c", base(d->name), letter);
	else
		snprintf(buf, size, "/dev/r%s%c", d->name, letter);
}

static int
mkfs_steps(const struct dt_disk *d, int letter, int entry, int kind,
    uint64_t nsect, const char *vlabel, char (*out)[DT_INFOLEN], int n,
    int max)
{
	char dev[300], opt[48] = "", why[128];
	int spc, k = 0;

	rdev(d, letter, entry, dev, sizeof(dev));
	n = step(out, n, max, "clear the first 512K, so that no old superblock "
	    "is found%s", kind == DT_FS_FFS1 || kind == DT_FS_FFS2 ?
	    " (not the disklabel sector, if it is there)" : "");
	switch (kind) {
	case DT_FS_FFS1:
	case DT_FS_FFS2:
		n = step(out, n, max, "newfs -O %d %s", kind == DT_FS_FFS1 ?
		    1 : 2, dev);
		break;
	case DT_FS_FAT16:
	case DT_FS_FAT32:
		if (vlabel[0] != '\0')
			snprintf(opt, sizeof(opt), " -L %s", vlabel);
		spc = dt_fat_spc(kind, nsect, d->secsize, why, sizeof(why));
		n = step(out, n, max, "newfs_msdos -F %d -c %d -a %u%s %s",
		    kind == DT_FS_FAT16 ? 16 : 32, spc, spc > 0 ?
		    dt_fat_size(kind, nsect, d->secsize, spc) : 0, opt, dev);
		n = step(out, n, max, "fsck_msdos -n %s (newfs_msdos can exit 0 "
		    "on a bad filesystem)", dev);
		break;
	case DT_FS_EXT2:
		if (vlabel[0] != '\0')
			snprintf(opt, sizeof(opt), " -v %s", vlabel);
		for (k = 0; letter == 0 && k < d->nouter; k++)
			if (d->outer[k].index == entry &&
			    dt_ext2_any_fstype(d, k)) {
				n = step(out, n, max, "newfs_ext2fs -I%s %s (its "
				    "letter has the fstype of the entry type, "
				    "not ext2fs)", opt, dev);
				break;
			}
		if (letter != 0 || k == d->nouter)
			n = step(out, n, max, "newfs_ext2fs%s %s", opt, dev);
		n = step(out, n, max, "fsck_ext2fs -p %s", dev);
		break;
	default:
		break;
	}
	return n;
}

static const char *
fstab_type(int fstype)
{
	return fstype == FS_MSDOS ? "msdos" : fstype == FS_EXT2FS ? "ext2fs" :
	    "ffs";
}

static void
duid(const struct dt_disk *d, char *buf, size_t size)
{
	if (d->duid[0] != '\0' && !d->newlabel)
		snprintf(buf, size, "%s", d->duid);
	else
		snprintf(buf, size, "%s", "<new duid>");
}

/* The letters of entries in a new label, but the label's first one. */
static int
letter_steps(const struct dt_disk *d, int skip, char (*out)[DT_INFOLEN],
    int n, int max)
{
	const struct dt_part *p;
	int k;

	for (k = 0; k < d->npart; k++) {
		p = &d->part[k];
		if (k != skip && p->letter != 0 && p->origin == DT_FROM_OUTER)
			n = step(out, n, max, "disklabel: %c is %s entry %d, as "
			    "the kernel shows it", p->letter, what(d->table),
			    d->outer[p->outer].index);
	}
	return n;
}

static int
added_step(const struct dt_disk *d, const struct dt_op *op, int entry,
    char (*out)[DT_INFOLEN], int n, int max)
{
	if (op->added == 0)
		return n;
	if (op->found != DT_FS_NONE)	/* recover */
		return step(out, n, max, "disklabel: add %c for %s entry %d, "
		    "the device to mount it", op->added, what(d->table), entry);
	return step(out, n, max, "disklabel: add %c for %s entry %d (newfs "
	    "and fsck need a device)", op->added, what(d->table), entry);
}

/* The block device of a raw one: the e2fsprogs tools need it. */
static void
blockdev(const char *raw, char *buf, size_t size)
{
	if (strncmp(raw, "/dev/r", 6) == 0)
		snprintf(buf, size, "/dev/%s", raw + 6);
	else
		snprintf(buf, size, "%s", raw);
}

/* The area and c of a label, when op changed them. */
static int
area_steps(const struct dt_disk *before, const struct dt_disk *after,
    char (*out)[DT_INFOLEN], int n, int max)
{
	const struct dt_part *bc = &before->part['c' - 'a'];
	const struct dt_part *ac = &after->part['c' - 'a'];

	if (!after->haslabel)
		return n;
	if (after->bstart != before->bstart || after->bend != before->bend)
		n = step(out, n, max, "disklabel: OpenBSD area %llu to %llu (it "
		    "was %llu to %llu)", (unsigned long long)after->bstart,
		    (unsigned long long)after->bend,
		    (unsigned long long)before->bstart,
		    (unsigned long long)before->bend);
	if (after->npart > 'c' - 'a' && before->npart > 'c' - 'a' &&
	    ac->size != bc->size)
		n = step(out, n, max, "disklabel: c covers the whole disk again: "
		    "%llu sectors (it had %llu)", (unsigned long long)ac->size,
		    (unsigned long long)bc->size);
	return n;
}

/*
 * The steps of a resize. FFS: fsck_ffs -f -p (growfs refuses a filesystem
 * that is not clean), the label, growfs, fsck_ffs -p. ext2: e2fsck -f -p
 * (resize2fs wants a checked filesystem), then resize2fs after the tables
 * when it grows and before them when it gets smaller, then e2fsck -f -n.
 * An entry with no letter yet gets one in the tables, so its e2fsck -f -p
 * comes after them.
 */
static int
resize_steps(const struct dt_disk *before, const struct dt_disk *after,
    const struct dt_op *op, char (*out)[DT_INFOLEN], int n, int max)
{
	const struct dt_outer *o = NULL;
	const struct dt_part *p;
	char hs[16], hw[16], dev[300], bdev[300], table[DT_INFOLEN];
	unsigned long long kb;
	int grow = op->len > op->was_len, k;

	dt_human(op->len * after->secsize, hs, sizeof(hs));
	dt_human(op->was_len * after->secsize, hw, sizeof(hw));
	if (op->letter != 0) {
		snprintf(table, sizeof(table), "disklabel: %c: size %llu to %llu "
		    "(%s to %s)", op->letter, (unsigned long long)op->was_len,
		    (unsigned long long)op->len, hw, hs);
		rdev(after, op->letter, 0, dev, sizeof(dev));
	} else {
		o = &after->outer[op->slot];
		snprintf(table, sizeof(table), "%s: entry %d: sectors %llu to "
		    "%llu (%s; it was %s)", what(after->table), o->index,
		    (unsigned long long)o->start,
		    (unsigned long long)(o->start + o->size - 1), hs, hw);
		rdev(after, 0, o->index, dev, sizeof(dev));
	}
	blockdev(dev, bdev, sizeof(bdev));
	kb = (unsigned long long)(op->len * after->secsize / 1024);

	switch (op->was_fs) {
	case DT_FS_FFS1:
	case DT_FS_FFS2:
		n = step(out, n, max, "fsck_ffs -f -p %s (growfs needs a clean "
		    "filesystem)", dev);
		n = step(out, n, max, "%s", table);
		if (op->fs_bytes != 0 &&
		    op->fs_bytes < op->len * after->secsize) {
			dt_human(op->fs_bytes, hs, sizeof(hs));
			n = step(out, n, max, "growfs -y %s (the filesystem "
			    "gets %s: growfs adds whole cylinder groups only)",
			    dev, hs);
		} else
			n = step(out, n, max, "growfs -y %s", dev);
		n = step(out, n, max, "fsck_ffs -p %s (growfs leaves the "
		    "filesystem not clean)", dev);
		return n;
	case DT_FS_EXT2:
		if (op->added == 0)
			n = step(out, n, max, "e2fsck -f -p %s (resize2fs needs a "
			    "checked filesystem)", bdev);
		if (!grow)
			n = step(out, n, max, "resize2fs %s %lluK", bdev, kb);
		break;
	default:
		break;
	}
	n = step(out, n, max, "%s", table);
	if (o != NULL && o->openbsd)
		n = area_steps(before, after, out, n, max);
	if (o != NULL)
		for (k = 0; k < after->npart; k++) {
			p = &after->part[k];
			if (p->letter != 0 && p->letter != op->added &&
			    p->origin == DT_FROM_OUTER && p->outer == op->slot)
				n = step(out, n, max, "disklabel: %c: size %llu, as "
				    "its entry", p->letter,
				    (unsigned long long)p->size);
		}
	n = added_step(after, op, o != NULL ? o->index : 0, out, n, max);
	if (op->was_fs == DT_FS_EXT2) {
		if (op->added != 0)
			n = step(out, n, max, "e2fsck -f -p %s (resize2fs needs a "
			    "checked filesystem)", bdev);
		if (grow)
			n = step(out, n, max, "resize2fs %s %lluK", bdev, kb);
		n = step(out, n, max, "e2fsck -f -n %s", bdev);
	}
	return n;
}

/* The read-only check of a filesystem before or after a move or copy. */
static int
check_step(const char *dev, int kind, const char *when,
    char (*out)[DT_INFOLEN], int n, int max)
{
	switch (kind) {
	case DT_FS_FFS1:
	case DT_FS_FFS2:
		return step(out, n, max, "fsck_ffs -f -n %s (%s)", dev, when);
	case DT_FS_EXT2:
		/* The block device for e2fsck (exec.c, check_fs). */
		if (dt_e2fsck() != NULL && strncmp(dev, "/dev/r", 6) == 0)
			return step(out, n, max, "e2fsck -f -n /dev/%s (%s)",
			    dev + 6, when);
		return step(out, n, max, "fsck_ext2fs -f -n %s (%s)", dev, when);
	default:
		return step(out, n, max, "fsck_msdos -n %s (%s)", dev, when);
	}
}

static void
journal_name(const struct dt_disk *d, char *buf, size_t size)
{
	if (d->image)
		snprintf(buf, size, "%s.disktool/move.journal", base(d->name));
	else
		snprintf(buf, size, "%s", "/var/db/disktool/move.journal");
}

/*
 * The steps of a move: a check, the data in chunks with the journal, the
 * tables after the last chunk, a check. Swap moves in the tables only.
 */
/* The own letters of d: "a, d and e". */
static void
own_letters(const struct dt_disk *d, char *buf, size_t size)
{
	char l[DT_MAXPART];
	int k, m = 0;

	for (k = 0; k < d->npart; k++)
		if (dt_own_letter(&d->part[k]))
			l[m++] = d->part[k].letter;
	buf[0] = '\0';
	if (m == 0) {
		dt_strlcpy(buf, "no letters", size);
		return;
	}
	for (k = 0; k < m; k++)
		snprintf(buf + strlen(buf), size - strlen(buf), "%s%c",
		    k == 0 ? "" : k == m - 1 ? " and " : ", ", l[k]);
}

/*
 * The steps of a move of the OpenBSD entry: a check of each filesystem,
 * the data, the entry, the disklabel, a check of each, and installboot
 * when the disk boots by MBR.
 */
static int
area_move_steps(const struct dt_disk *before, const struct dt_disk *after,
    const struct dt_op *op, char (*out)[DT_INFOLEN], int n, int max)
{
	const struct dt_outer *o = &after->outer[op->slot];
	const struct dt_part *p;
	char dev[300], hs[16], hc[16], jn[300], ls[64];
	uint64_t chunk = dt_move_chunk(after->secsize), shift, keep;
	int k;

	for (k = 0; k < before->npart; k++) {
		p = &before->part[k];
		if (!dt_own_letter(p) || !dt_checked_fs(p->fs.kind))
			continue;
		rdev(before, p->letter, 0, dev, sizeof(dev));
		n = check_step(dev, p->fs.kind, "before the move", out, n, max);
	}
	own_letters(before, ls, sizeof(ls));
	dt_human(op->len * after->secsize, hs, sizeof(hs));
	dt_human(chunk * after->secsize, hc, sizeof(hc));
	journal_name(after, jn, sizeof(jn));
	shift = op->off > op->was_off ? op->off - op->was_off :
	    op->was_off - op->off;
	n = step(out, n, max, "move the data of the OpenBSD partition (its "
	    "disklabel and %s, %s): sectors %llu to %llu to sectors %llu to "
	    "%llu, in pieces of %s from its %s", ls, hs,
	    (unsigned long long)op->was_off,
	    (unsigned long long)(op->was_off + op->len - 1),
	    (unsigned long long)op->off,
	    (unsigned long long)(op->off + op->len - 1), hc,
	    op->off < op->was_off ? "start" : "end");
	n = step(out, n, max, "journal: %s, after each piece%s", jn,
	    shift < chunk && shift < op->len ? "; each piece goes in it "
	    "first, as the move is shorter than a piece" : "");
	keep = before->labelsect;
	if (keep >= op->off && keep < op->off + op->len)
		n = step(out, n, max, "the data for sector %llu waits in the "
		    "journal: that sector holds the disklabel until the tables "
		    "show the new place", (unsigned long long)keep);
	n = step(out, n, max, "%s: entry %d: sectors %llu to %llu (they were "
	    "%llu to %llu), after the last piece", what(after->table),
	    o->index, (unsigned long long)op->off,
	    (unsigned long long)(op->off + o->size - 1),
	    (unsigned long long)op->was_off,
	    (unsigned long long)(op->was_off + o->size - 1));
	n = step(out, n, max, "disklabel: in sector %llu, with the same duid: "
	    "the OpenBSD area %llu to %llu, and %s %llu sectors %s",
	    (unsigned long long)after->labelsect,
	    (unsigned long long)after->bstart,
	    (unsigned long long)after->bend, ls, (unsigned long long)shift,
	    op->off > op->was_off ? "higher" : "lower");
	if (keep >= op->off && keep < op->off + op->len)
		n = step(out, n, max, "sector %llu: its data, from the journal",
		    (unsigned long long)keep);
	if (op->bootagain)
		n = step(out, n, max, "installboot -v -r FOLDER %s "
		    "/usr/mdec/biosboot FOLDER/boot: biosboot holds the place "
		    "of /boot on a, which moved; the /boot of the disk stays",
		    after->name);
	else
		n = step(out, n, max, "no installboot: sector %llu, the start "
		    "of the OpenBSD partition, holds no biosboot (a boot by UEFI "
		    "needs nothing more)", (unsigned long long)op->was_off);
	n = step(out, n, max, "journal: removed");
	for (k = 0; k < after->npart; k++) {
		p = &after->part[k];
		if (!dt_own_letter(p) || !dt_checked_fs(p->fs.kind))
			continue;
		rdev(after, p->letter, 0, dev, sizeof(dev));
		n = check_step(dev, p->fs.kind, "after the move", out, n, max);
	}
	return n;
}

/*
 * The extended boot records that a change of the MBR writes, and the
 * logical entries that get other numbers (Phase 15).
 */
static int
ebr_steps(const struct dt_disk *before, const struct dt_disk *after,
    char (*out)[DT_INFOLEN], int n, int max)
{
	const struct dt_outer *o, *nx, *p, *pn, *e;
	int bi[DT_MAXOUTER], ai[DT_MAXOUTER], nb = 0, na, k, j, x, bx;
	char typ[48], next[48], re[DT_INFOLEN];
	size_t len = 0;

	if (after->table != DT_TAB_MBR || (x = dt_ext_slot(after)) == -1)
		return n;
	e = &after->outer[x];
	bx = dt_ext_slot(before);
	if (bx != -1)
		nb = dt_logical_order(before, bi, DT_MAXOUTER);
	na = dt_logical_order(after, ai, DT_MAXOUTER);
	if (na == 0) {
		if (bx == -1 || before->outer[bx].start != e->start || nb > 0)
			n = step(out, n, max, "MBR: an empty extended boot "
			    "record in sector %llu, the start of the extended "
			    "entry", (unsigned long long)e->start);
		return n;
	}
	for (k = 0; k < na; k++) {
		o = &after->outer[ai[k]];
		nx = k + 1 < na ? &after->outer[ai[k + 1]] : NULL;
		p = pn = NULL;
		for (j = 0; j < nb; j++)
			if (before->outer[bi[j]].ebr == o->ebr) {
				p = &before->outer[bi[j]];
				pn = j + 1 < nb ? &before->outer[bi[j + 1]] :
				    NULL;
				break;
			}
		if (p != NULL && p->start == o->start && p->size == o->size &&
		    p->mbrtype == o->mbrtype && (pn == NULL) == (nx == NULL) &&
		    (nx == NULL || (pn->ebr == nx->ebr &&
		    pn->start == nx->start && pn->size == nx->size)))
			continue;
		dt_outer_type(after, ai[k], typ, sizeof(typ));
		if (nx != NULL)
			snprintf(next, sizeof(next), "the next one is in sector "
			    "%llu", (unsigned long long)nx->ebr);
		else
			snprintf(next, sizeof(next), "%s", "it is the last one");
		n = step(out, n, max, "MBR: the extended boot record in sector "
		    "%llu: logical entry %d, sectors %llu to %llu, type %s; %s",
		    (unsigned long long)o->ebr, o->index,
		    (unsigned long long)o->start,
		    (unsigned long long)(o->start + o->size - 1), typ, next);
	}
	/* Numbers in the order of the disk: an entry before gives a new one. */
	re[0] = '\0';
	for (k = 0; k < na; k++) {
		o = &after->outer[ai[k]];
		for (j = 0; j < nb; j++) {
			p = &before->outer[bi[j]];
			if (p->start == o->start && p->size == o->size &&
			    p->index != o->index && len < sizeof(re))
				len += (size_t)snprintf(re + len, sizeof(re) -
				    len, "%smbr%d is now mbr%d", len > 0 ?
				    ", " : "", p->index, o->index);
		}
	}
	if (re[0] != '\0')
		n = step(out, n, max, "logical entries are numbered in the order "
		    "of the disk: %s", re);
	return n;
}

static int
move_steps(const struct dt_disk *before, const struct dt_disk *after,
    const struct dt_op *op, char (*out)[DT_INFOLEN], int n, int max)
{
	const struct dt_part *p = NULL, *q;
	const struct dt_outer *o = NULL;
	char who[32], table[DT_INFOLEN], dev[300], hs[16], hc[16], jn[300];
	uint64_t chunk = dt_move_chunk(after->secsize), shift;
	int k;

	if (op->area)
		return area_move_steps(before, after, op, out, n, max);
	if (op->letter != 0) {
		p = &after->part[op->slot];
		snprintf(who, sizeof(who), "%c", p->letter);
		snprintf(table, sizeof(table), "disklabel: %c: offset %llu to "
		    "%llu", p->letter, (unsigned long long)op->was_off,
		    (unsigned long long)op->off);
	} else {
		o = &after->outer[op->slot];
		snprintf(who, sizeof(who), "%s entry %d", what(after->table),
		    o->index);
		snprintf(table, sizeof(table), "%s: entry %d: sectors %llu to "
		    "%llu (they were %llu to %llu)", what(after->table),
		    o->index, (unsigned long long)op->off,
		    (unsigned long long)(op->off + op->len - 1),
		    (unsigned long long)op->was_off,
		    (unsigned long long)(op->was_off + op->len - 1));
	}
	if (p != NULL && p->fstype == FS_SWAP && p->fs.kind == DT_FS_NONE)
		return step(out, n, max, "%s (swap: there is no data to move)",
		    table);
	rdev(before, op->letter, o != NULL ? o->index : 0, dev, sizeof(dev));
	if (dt_checked_fs(op->was_fs))
		n = check_step(dev, op->was_fs, "before the move", out, n, max);
	dt_human(op->len * after->secsize, hs, sizeof(hs));
	dt_human(chunk * after->secsize, hc, sizeof(hc));
	journal_name(after, jn, sizeof(jn));
	shift = op->off > op->was_off ? op->off - op->was_off :
	    op->was_off - op->off;
	n = step(out, n, max, "move the data of %s (%s): sectors %llu to %llu "
	    "to sectors %llu to %llu, in pieces of %s from its %s", who, hs,
	    (unsigned long long)op->was_off,
	    (unsigned long long)(op->was_off + op->len - 1),
	    (unsigned long long)op->off,
	    (unsigned long long)(op->off + op->len - 1), hc,
	    op->off < op->was_off ? "start" : "end");
	n = step(out, n, max, "journal: %s, after each piece%s", jn,
	    shift < chunk && shift < op->len ? "; each piece goes in it "
	    "first, as the move is shorter than a piece" : "");
	if (op->keepebr != 0)
		n = step(out, n, max, "the data for sector %llu waits in the "
		    "journal: that sector holds the extended boot record of %s "
		    "until the tables show the new place",
		    (unsigned long long)op->keepebr, who);
	n = step(out, n, max, "%s (after the last piece)", table);
	if (o != NULL)
		n = ebr_steps(before, after, out, n, max);
	if (op->keepebr != 0)
		n = step(out, n, max, "sector %llu: its data, from the journal",
		    (unsigned long long)op->keepebr);
	if (o != NULL)
		for (k = 0; k < after->npart; k++) {
			q = &after->part[k];
			if (q->letter != 0 && q->origin == DT_FROM_OUTER &&
			    q->outer == op->slot)
				n = step(out, n, max, "disklabel: %c: offset "
				    "%llu, as its entry", q->letter,
				    (unsigned long long)q->off);
		}
	n = step(out, n, max, "journal: removed");
	rdev(after, op->letter, o != NULL ? o->index : 0, dev, sizeof(dev));
	if (dt_checked_fs(op->was_fs))
		n = check_step(dev, op->was_fs, "after the move", out, n, max);
	return n;
}

/* The device of the source of a copy. */
static void
source_dev(const struct dt_disk *d, const struct dt_op *op, char *buf,
    size_t size)
{
	const struct dt_srcpart *sp = &op->src;

	if (op->from[0] == '\0')
		rdev(d, sp->letter, sp->entry, buf, size);
	else if (sp->dev == 0)
		snprintf(buf, size, "<the letter that the kernel shows for %s "
		    "on %s>", sp->name, sp->disk);
	else if (d->image)
		snprintf(buf, size, "%s:%c", base(sp->disk), sp->dev);
	else
		snprintf(buf, size, "/dev/r%s%c", sp->disk, sp->dev);
}

/* The steps of a copy: a check, the data, the new partition, a check. */
static int
copy_steps(const struct dt_disk *before, const struct dt_disk *after,
    const struct dt_op *op, char (*out)[DT_INFOLEN], int n, int max)
{
	const struct dt_srcpart *sp = &op->src;
	const struct dt_part *p;
	const struct dt_outer *o;
	char dev[300], hs[16], hc[16], typ[48], from[300];
	int kind = op->was_fs;

	source_dev(before, op, dev, sizeof(dev));
	if (dt_checked_fs(kind))
		n = check_step(dev, kind, "the source", out, n, max);
	dt_human(op->len * after->secsize, hs, sizeof(hs));
	dt_human(dt_move_chunk(after->secsize) * after->secsize, hc,
	    sizeof(hc));
	if (op->from[0] != '\0')
		snprintf(from, sizeof(from), "%s of %s", sp->name,
		    after->image ? base(sp->disk) : sp->disk);
	else
		snprintf(from, sizeof(from), "%s", sp->name);
	n = step(out, n, max, "copy the data of %s (%s): sectors %llu to %llu "
	    "to sectors %llu to %llu, in pieces of %s", from, hs,
	    (unsigned long long)sp->off,
	    (unsigned long long)(sp->off + sp->len - 1),
	    (unsigned long long)op->off,
	    (unsigned long long)(op->off + op->len - 1), hc);
	if (op->to_letter != 0) {
		p = &after->part[op->slot];
		if (!before->haslabel) {
			n = step(out, n, max, "disklabel: write a new disklabel "
			    "in sector %llu, OpenBSD area %llu to %llu, with a "
			    "new duid", (unsigned long long)after->labelsect,
			    (unsigned long long)after->bstart,
			    (unsigned long long)after->bend);
			n = letter_steps(after, op->slot, out, n, max);
		}
		n = step(out, n, max, "disklabel: add %c: offset %llu, size %llu "
		    "(%s), fstype %s (after the data)", p->letter,
		    (unsigned long long)op->off, (unsigned long long)op->len,
		    hs, dt_fstype_name(p->fstype));
	} else {
		o = &after->outer[op->slot];
		dt_outer_type(after, op->slot, typ, sizeof(typ));
		n = step(out, n, max, "%s: add entry %d: sectors %llu to %llu "
		    "(%s), type %s (after the data)", what(after->table),
		    o->index, (unsigned long long)op->off,
		    (unsigned long long)(op->off + op->len - 1), hs, typ);
		n = added_step(after, op, o->index, out, n, max);
	}
	rdev(after, op->to_letter, op->to_entry, dev, sizeof(dev));
	if (dt_checked_fs(kind))
		n = check_step(dev, kind, "the copy", out, n, max);
	return n;
}

static const char *const layouts[] = {
	"10 partitions, the layout for large disks",
	"4 partitions, the layout for medium disks",
	"2 partitions, the layout for small disks",
	"1 partition, the layout for very small disks"
};

static int
auto_steps(const struct dt_disk *before, const struct dt_disk *after,
    const struct dt_op *op, char (*out)[DT_INFOLEN], int n, int max)
{
	const struct dt_part *p;
	char hs[16], id[32], text[2048], fb[48], *line, *next;
	int i;

	if (!before->haslabel) {
		n = step(out, n, max, "disklabel: write a new disklabel in sector "
		    "%llu, OpenBSD area %llu to %llu, with a new duid",
		    (unsigned long long)after->labelsect,
		    (unsigned long long)after->bstart,
		    (unsigned long long)after->bend);
		n = letter_steps(after, -1, out, n, max);
	}
	dt_human(op->ramused, hs, sizeof(hs));
	if (op->ramused == 0)
		n = step(out, n, max, "the automatic layout of disklabel -A, "
		    "with no RAM size (swap and /var do not grow): %s",
		    layouts[op->layout]);
	else
		n = step(out, n, max, "the automatic layout of disklabel -A, for "
		    "%s of RAM (%s): %s", hs, op->ram != 0 ? "ram=" :
		    "this machine's", layouts[op->layout]);
	for (i = 0; op->autoletters[i] != '\0'; i++) {
		p = &after->part[op->autoletters[i] - 'a'];
		dt_human(p->size * after->secsize, hs, sizeof(hs));
		if (p->fstype == FS_BSDFFS)
			snprintf(fb, sizeof(fb), ", fsize %u, bsize %u",
			    (unsigned)DISKLABELV1_FFS_FSIZE(p->fragblock),
			    (unsigned)DISKLABELV1_FFS_BSIZE(p->fragblock));
		else
			fb[0] = '\0';
		n = step(out, n, max, "disklabel: add %c: offset %llu, size %llu "
		    "(%s), fstype %s%s%s%s", p->letter,
		    (unsigned long long)p->off, (unsigned long long)p->size, hs,
		    dt_fstype_name(p->fstype), fb, p->mount[0] != '\0' ?
		    ", for " : "", p->mount);
	}
	for (i = 0; op->autoletters[i] != '\0'; i++) {
		p = &after->part[op->autoletters[i] - 'a'];
		if (p->plan & DT_PLAN_FORMAT)
			n = mkfs_steps(after, p->letter, 0, p->planfs, p->size,
			    "", out, n, max);
	}
	duid(after, id, sizeof(id));
	n = step(out, n, max, "%s", "the fstab of the new system (this "
	    "system's /etc/fstab does not change):");
	if (dt_auto_fstab(after, op, id, text, sizeof(text)) == 0)
		for (line = text; *line != '\0'; line = next) {
			if ((next = strchr(line, '\n')) == NULL)
				next = line + strlen(line);
			else
				*next++ = '\0';
			n = step(out, n, max, "  %s", line);
		}
	if (op->fstabfile[0] != '\0')
		n = step(out, n, max, "write these lines to %s (a new file)",
		    op->fstabfile);
	return n;
}

static int
boot_steps(const struct dt_disk *d, const struct dt_op *op,
    char (*out)[DT_INFOLEN], int n, int max)
{
	const struct dt_part *p;
	const char *name = d->image ? base(d->name) : d->name;
	uint64_t at;

	if (d->table == DT_TAB_GPT) {
		p = outer_letter((struct dt_disk *)(uintptr_t)d, op->slot);
		return step(out, n, max, "installboot -v %s: copies BOOTX64.EFI "
		    "and BOOTIA32.EFI from /usr/mdec of this system to /efi/BOOT "
		    "in GPT entry %d (%c); a GPT disk boots by UEFI only",
		    name, d->outer[op->slot].index, p != NULL ? p->letter :
		    '?');
	}
	at = d->outer[d->obsd].start;
	if (d->image)
		n = step(out, n, max, "mount %s:a (ffs) on a new folder in /tmp",
		    name);
	else
		n = step(out, n, max, "mount /dev/%sa (ffs) on a new folder in "
		    "/tmp", name);
	n = step(out, n, max, "installboot -v -r FOLDER %s /usr/mdec/biosboot "
	    "/usr/mdec/boot: copies boot to the root folder of a, and writes "
	    "biosboot in sector %llu, the start of the OpenBSD partition", name,
	    (unsigned long long)at);
	return step(out, n, max, "%s", "unmount a, and remove the folder");
}

/* The level of bioctl -c: 1, C ... */
static const char *
sr_levelarg(int level)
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

static int
sr_steps(const struct dt_disk *d, const struct dt_op *op,
    char (*out)[DT_INFOLEN], int n, int max)
{
	const struct dt_chunkref *r;
	char list[DT_INFOLEN], name[300], pf[300] = "", hs[16];
	size_t len;
	int i;

	list[0] = '\0';
	for (i = 0; i < op->nchunk; i++) {
		chunk_name(d, &op->chunk[i], name, sizeof(name));
		len = strlen(list);
		snprintf(list + len, sizeof(list) - len, "%s%s%s",
		    i > 0 ? "," : "", d->image ? "" : "/dev/", name);
	}
	if (op->passfile[0] != '\0')
		snprintf(pf, sizeof(pf), " -p %s", op->passfile);
	switch (op->kind) {
	case DT_OP_SOFTRAID:
		for (i = 0; i < op->nchunk; i++) {
			r = &op->chunk[i];
			if (!r->srvalid)
				continue;
			chunk_name(d, r, name, sizeof(name));
			n = step(out, n, max, "clear the old softraid metadata "
			    "of %s (%s, chunk %u of %u): sectors 16 to 79 of it, "
			    "so that bioctl makes a new volume", name,
			    dt_sr_level(r->srlevel), r->srchunkid + 1,
			    r->srnchunk);
		}
		dt_human(op->fs_bytes, hs, sizeof(hs));
		n = step(out, n, max, "bioctl -C force -c %s%s -l %s softraid0: "
		    "a new %s volume of %s, as a new disk",
		    sr_levelarg(op->level), pf, list, dt_sr_level(
		    (uint32_t)op->level), hs);
		if (op->level == 'C' && op->passfile[0] == '\0')
			n = step(out, n, max, "%s", "bioctl asks for the new "
			    "passphrase twice, on the terminal");
		break;
	case DT_OP_ATTACH:
		n = step(out, n, max, "bioctl -c %s%s -l %s softraid0: attaches "
		    "the %s volume of the metadata again, as a new disk",
		    sr_levelarg(op->level), pf, list,
		    dt_sr_level((uint32_t)op->level));
		if (op->level == 'C' && op->passfile[0] == '\0')
			n = step(out, n, max, "%s", "bioctl asks for the "
			    "passphrase, on the terminal");
		break;
	case DT_OP_DETACH:
		n = step(out, n, max, "bioctl -d %s: detaches the volume; disk "
		    "%s goes, and its chunks are free", op->vdev, op->vdev);
		break;
	}
	return n;
}

/*
 * The steps that Apply will run for op, which took before to after, as
 * lines of text. "disktool apply -n" prints them.
 */
int
dt_op_steps(const struct dt_disk *before, const struct dt_disk *after,
    const struct dt_op *op, char (*out)[DT_INFOLEN], int max)
{
	const struct dt_part *p;
	const struct dt_outer *o;
	struct dt_op c;
	char hs[16], dev[300], bdev[300], typ[48], id[32], *s;
	const char *w = what(after->table);
	int n = 0, k;

	switch (op->kind) {
	case DT_OP_INIT:
		if (op->table == DT_TAB_NONE && before->table == DT_TAB_GPT) {
			k = (int)dt_gpt_entsect(before);
			n = step(out, n, max, "write zeros over the GPT, which has "
			    "no entries: the protective MBR (sector 0), the "
			    "primary GPT (sectors 1 to %llu) and the backup GPT "
			    "(sectors %llu to %llu)", (unsigned long long)
			    (before->gpt_partlba + (uint64_t)k - 1),
			    (unsigned long long)(before->gpt_alt - (uint64_t)k),
			    (unsigned long long)before->gpt_alt);
			break;
		}
		if (op->table == DT_TAB_NONE) {
			n = step(out, n, max, "%s", "write zeros over sector 0: "
			    "the MBR, which has no entries, and its boot code "
			    "go");
			break;
		}
		if (before->table != DT_TAB_NONE)
			n = step(out, n, max, "this replaces the %s, which has no "
			    "entries", what(before->table));
		if (op->table == DT_TAB_GPT)
			n = step(out, n, max, "write a new GPT: a protective "
			    "MBR with the boot code of /usr/mdec/mbr, usable "
			    "sectors %llu to %llu, a new disk guid",
			    (unsigned long long)after->gpt_first,
			    (unsigned long long)after->gpt_last);
		else
			n = step(out, n, max, "%s", "write a new MBR with no "
			    "entries, with the boot code of /usr/mdec/mbr");
		if (before->table == DT_TAB_GPT && op->table == DT_TAB_MBR)
			n = step(out, n, max, "clear the GPT headers in sectors 1 "
			    "and %llu, as fdisk -i does",
			    (unsigned long long)before->gpt_alt);
		break;
	case DT_OP_CREATE:
		dt_human(op->len * after->secsize, hs, sizeof(hs));
		if (op->letter != 0) {
			p = &after->part[op->slot];
			if (!before->haslabel) {
				n = step(out, n, max, "disklabel: write a new "
				    "disklabel in sector %llu, OpenBSD area "
				    "%llu to %llu, with a new duid",
				    (unsigned long long)after->labelsect,
				    (unsigned long long)after->bstart,
				    (unsigned long long)after->bend);
				n = letter_steps(after, op->slot, out, n, max);
			}
			n = step(out, n, max, "disklabel: add %c: offset %llu, "
			    "size %llu (%s), fstype %s", p->letter,
			    (unsigned long long)op->off,
			    (unsigned long long)op->len, hs,
			    dt_fstype_name(p->fstype));
			if (p->plan & DT_PLAN_FORMAT)
				n = mkfs_steps(after, p->letter, 0, p->planfs,
				    p->size, p->fs.label, out, n, max);
			if (p->mount[0] != '\0') {
				duid(after, id, sizeof(id));
				n = step(out, n, max, "fstab: add %s.%c %s %s "
				    "rw 1 2 (with a backup of /etc/fstab)", id,
				    p->letter, p->mount, fstab_type(p->fstype));
			}
		} else {
			o = &after->outer[op->slot];
			dt_outer_type(after, op->slot, typ, sizeof(typ));
			if (op->kind == DT_OP_CREATE && op->found == DT_FS_NONE &&
			    before->obsd < 0 && after->obsd == op->slot)
				n = step(out, n, max, "disklabel: write zeros "
				    "over sector %llu if an old disklabel is "
				    "there, so that the new entry does not show "
				    "it", (unsigned long long)(op->off +
				    DOS_LABELSECTOR));
			n = step(out, n, max, "%s: add entry %d: sectors %llu to "
			    "%llu (%s), type %s%s%s%s%s", w, o->index,
			    (unsigned long long)op->off,
			    (unsigned long long)(op->off + op->len - 1), hs, typ,
			    o->name[0] != '\0' ? ", name \"" : "", o->name,
			    o->name[0] != '\0' ? "\"" : "",
			    o->active ? (after->table == DT_TAB_GPT ?
			    ", bootable" : ", active") : "");
			n = ebr_steps(before, after, out, n, max);
			n = added_step(after, op, o->index, out, n, max);
			if (o->plan & DT_PLAN_FORMAT)
				n = mkfs_steps(after, 0, o->index, o->planfs,
				    o->size, after->outerfs[op->slot].label,
				    out, n, max);
		}
		break;
	case DT_OP_DELETE:
		if (op->entry < 0) {
			p = &before->part[op->slot];
			n = step(out, n, max, "disklabel: delete %c (offset "
			    "%llu, size %llu)", p->letter,
			    (unsigned long long)p->off,
			    (unsigned long long)p->size);
			if (p->fs.kind != DT_FS_NONE)
				n = step(out, n, max, "the %s filesystem on %c "
				    "is lost", dt_fs_name(p->fs.kind),
				    p->letter);
			if (p->mount[0] != '\0' && !(p->plan & DT_PLAN_NEW))
				n = step(out, n, max, "note: /etc/fstab may "
				    "still name %c (%s)", p->letter, p->mount);
		} else {
			o = &before->outer[op->slot];
			n = step(out, n, max, "%s: delete entry %d (sectors "
			    "%llu to %llu)", w, o->index,
			    (unsigned long long)o->start,
			    (unsigned long long)(o->start + o->size - 1));
			n = ebr_steps(before, after, out, n, max);
			if (op->dropped != 0)
				n = step(out, n, max, "disklabel: delete %c, "
				    "the letter of %s entry %d", op->dropped, w,
				    o->index);
			if (before->outerfs[op->slot].kind != DT_FS_NONE)
				n = step(out, n, max, "the %s filesystem in it "
				    "is lost",
				    dt_fs_name(before->outerfs[op->slot].kind));
		}
		break;
	case DT_OP_TYPE:
		if (op->letter != 0)
			n = step(out, n, max, "disklabel: %c: fstype %s to %s",
			    op->letter, dt_fstype_name(op->was_fstype),
			    dt_fstype_name(op->fstype));
		else {
			dt_outer_type(after, op->slot, typ, sizeof(typ));
			n = step(out, n, max, "%s: entry %d: type to %s", w,
			    after->outer[op->slot].index, typ);
		}
		break;
	case DT_OP_FLAGS:
		o = &after->outer[op->slot];
		if (op->active != -1)
			n = step(out, n, max, "MBR: entry %d: %s", o->index,
			    op->active ? "active (no other entry is)" :
			    "not active");
		if (op->hasname)
			n = step(out, n, max, "GPT: entry %d: name \"%s\"",
			    o->index, o->name);
		if (op->bootable != -1)
			n = step(out, n, max, "GPT: entry %d: %s", o->index,
			    op->bootable ? "bootable" : "not bootable");
		break;
	case DT_OP_MOUNT:
		p = &after->part[op->slot];
		duid(after, id, sizeof(id));
		if (p->mount[0] == '\0')
			n = step(out, n, max, "fstab: remove the line for %s.%c"
			    " (with a backup of /etc/fstab)", id, p->letter);
		else
			n = step(out, n, max, "fstab: %s %s.%c %s %s rw 1 2 "
			    "(with a backup of /etc/fstab)", op->was[0] !=
			    '\0' ? "change to" : "add", id, p->letter, p->mount,
			    fstab_type(p->fstype));
		break;
	case DT_OP_FORMAT:
		if (op->was_fs > DT_FS_NONE)
			n = step(out, n, max, "this erases the %s filesystem "
			    "on %s", dt_fs_name(op->was_fs), op->letter != 0 ?
			    (snprintf(dev, sizeof(dev), "%c", op->letter), dev) :
			    (snprintf(dev, sizeof(dev), "%s %d", w,
			    op->entry), dev));
		if (op->letter != 0) {
			p = &after->part[op->slot];
			if (op->was_fstype != p->fstype)
				n = step(out, n, max, "disklabel: %c: fstype "
				    "%s to %s", p->letter, dt_fstype_name(
				    op->was_fstype), dt_fstype_name(p->fstype));
			n = mkfs_steps(after, p->letter, 0, op->fs, p->size,
			    p->fs.label, out, n, max);
		} else {
			n = added_step(after, op, op->entry, out, n, max);
			n = mkfs_steps(after, 0, op->entry, op->fs,
			    after->outer[op->slot].size,
			    after->outerfs[op->slot].label, out, n, max);
		}
		break;
	case DT_OP_CHECK:
		if (op->letter == 0)
			n = added_step(after, op, op->entry, out, n, max);
		rdev(after, op->letter, op->entry, dev, sizeof(dev));
		s = op->repair ? "-y" : "-n";
		switch (op->was_fs) {
		case DT_FS_FFS1:
		case DT_FS_FFS2:
			n = step(out, n, max, "fsck_ffs -f %s %s", s, dev);
			break;
		case DT_FS_EXT2:
			if (dt_e2fsck() != NULL &&
			    strncmp(dev, "/dev/r", 6) == 0) {
				/* The block device (exec.c, check_fs). */
				n = step(out, n, max, "read the ext2 "
				    "superblock");
				n = step(out, n, max, "e2fsck -f %s /dev/%s", s,
				    dev + 6);
				break;
			}
			n = step(out, n, max, "read the ext2 superblock (fsck_"
			    "ext2fs -n does not report a bad one)");
			n = step(out, n, max, "fsck_ext2fs -f %s %s", s, dev);
			break;
		default:
			n = step(out, n, max, "fsck_msdos %s %s", s, dev);
			break;
		}
		break;
	case DT_OP_RELABEL:
		if (op->letter == 0)
			n = added_step(after, op, op->entry, out, n, max);
		rdev(after, op->letter, op->entry, dev, sizeof(dev));
		blockdev(dev, bdev, sizeof(bdev));
		n = step(out, n, max, "%s", "save the sectors that hold the "
		    "label in the backup");
		n = step(out, n, max, "%s %s \"%s\"", op->was_fs == DT_FS_EXT2 ?
		    "e2label" : "fatlabel", bdev, op->vlabel);
		if (op->vlabel[0] != '\0')
			n = step(out, n, max, "read the label back: \"%s\"",
			    op->vlabel);
		else
			n = step(out, n, max, "%s", "read the label back: none");
		if (op->was_fs == DT_FS_EXT2)
			n = step(out, n, max, "e2fsck -f -n %s", bdev);
		else
			n = step(out, n, max, "fsck_msdos -n %s", dev);
		break;
	case DT_OP_RECOVER:
		n = step(out, n, max, "read sector %llu again: the %s that find "
		    "saw must be there, or Apply stops before it writes",
		    (unsigned long long)op->off, op->found == DT_FS_LABEL_FOUND ?
		    "disklabel" : dt_fs_name(op->found));
		c = *op;
		c.kind = DT_OP_CREATE;
		if (n < max)
			n += dt_op_steps(before, after, &c, out + n, max - n);
		if (op->found == DT_FS_LABEL_FOUND)
			n = step(out, n, max, "the disklabel in sector %llu comes "
			    "back with the entry: Apply reads it after the write",
			    (unsigned long long)(op->off + DOS_LABELSECTOR));
		else
			n = step(out, n, max, "no format: the %s and its data stay "
			    "as they are", dt_fs_name(op->found));
		break;
	case DT_OP_UUID:
		if (op->letter == 0)
			n = added_step(after, op, op->entry, out, n, max);
		rdev(after, op->letter, op->entry, dev, sizeof(dev));
		blockdev(dev, bdev, sizeof(bdev));
		if (op->was_fs == DT_FS_EXT2) {
			n = step(out, n, max, "%s", "save the superblock and each "
			    "copy of it in the backup");
			n = step(out, n, max, "tune2fs -U random %s", bdev);
			n = step(out, n, max, "%s", "read the UUID back: a new "
			    "one");
			n = step(out, n, max, "e2fsck -f -n %s", bdev);
		} else {
			n = step(out, n, max, "%s", "save the sectors that hold "
			    "the volume ID and the label in the backup");
			n = step(out, n, max, "mlabel -i %s -n \"::%s\"", bdev,
			    op->vlabel);
			n = step(out, n, max, "%s", "read the volume ID back: a "
			    "new one, with the label as it was");
			n = step(out, n, max, "fsck_msdos -n %s", dev);
		}
		break;
	case DT_OP_DUID:
		n = step(out, n, max, "disklabel: duid %s to %s", op->was[0] !=
		    '\0' ? op->was : "<new>", after->duid);
		if (after->image)
			break;
		/* The mount points of the model come from fstab (D19). */
		typ[0] = '\0';
		for (k = 0; k < before->npart; k++)
			if (before->part[k].letter != 0 &&
			    before->part[k].mount[0] != '\0') {
				snprintf(hs, sizeof(hs), "%s%c", typ[0] != '\0' ?
				    ", " : "", before->part[k].letter);
				strlcat(typ, hs, sizeof(typ));
			}
		if (op->nofstab && typ[0] != '\0')
			n = step(out, n, max, "fstab stays (fstab=no): the lines "
			    "of %s name no disk after this", typ);
		else if (op->nofstab)
			n = step(out, n, max, "%s", "fstab stays (fstab=no)");
		else
			n = step(out, n, max, "fstab: lines that name %s.x name "
			    "%s.x (with a backup of /etc/fstab)", op->was,
			    after->duid);
		break;
	case DT_OP_RESIZE:
		n = resize_steps(before, after, op, out, n, max);
		break;
	case DT_OP_FIXEND:
		n = step(out, n, max, "GPT: the backup header from sector %llu to "
		    "the last sector, %llu; usable sectors %llu to %llu (they "
		    "were %llu to %llu)", (unsigned long long)before->gpt_alt,
		    (unsigned long long)after->gpt_alt,
		    (unsigned long long)after->gpt_first,
		    (unsigned long long)after->gpt_last,
		    (unsigned long long)before->gpt_first,
		    (unsigned long long)before->gpt_last);
		n = step(out, n, max, "%s", "GPT: the protective MBR covers the "
		    "disk to its end");
		break;
	case DT_OP_AREA:
		n = area_steps(before, after, out, n, max);
		break;
	case DT_OP_MOVE:
		n = move_steps(before, after, op, out, n, max);
		break;
	case DT_OP_COPY:
		n = copy_steps(before, after, op, out, n, max);
		break;
	case DT_OP_AUTO:
		n = auto_steps(before, after, op, out, n, max);
		break;
	case DT_OP_INSTALLBOOT:
		n = boot_steps(after, op, out, n, max);
		break;
	case DT_OP_SOFTRAID:
	case DT_OP_ATTACH:
	case DT_OP_DETACH:
		n = sr_steps(after, op, out, n, max);
		break;
	default:
		break;
	}
	if (op->entry >= 0 && (op->kind == DT_OP_TYPE ||
	    op->kind == DT_OP_RESIZE || op->kind == DT_OP_FLAGS))
		n = ebr_steps(before, after, out, n, max);
	/* A label written on a disk that has grown (see dt_op_apply). */
	if (op->kind != DT_OP_AREA && !(op->kind == DT_OP_RESIZE &&
	    op->letter == 0 && after->outer[op->slot].openbsd) &&
	    before->haslabel && after->haslabel &&
	    before->npart > 'c' - 'a' && after->npart > 'c' - 'a' &&
	    before->part['c' - 'a'].size != after->part['c' - 'a'].size)
		n = step(out, n, max, "disklabel: c covers the whole disk again: "
		    "%llu sectors (it had %llu)",
		    (unsigned long long)after->part['c' - 'a'].size,
		    (unsigned long long)before->part['c' - 'a'].size);
	return n;
}
