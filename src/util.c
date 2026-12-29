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
 * util.c: byte order, CRC32, sizes, GUIDs, names and warnings.
 */
#include <sys/types.h>
#include <stddef.h>
#define DKTYPENAMES
#include <sys/disklabel.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "disktool.h"

uint16_t
dt_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

uint32_t
dt_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
	    (uint32_t)p[3] << 24;
}

uint64_t
dt_le64(const uint8_t *p)
{
	return (uint64_t)dt_le32(p) | (uint64_t)dt_le32(p + 4) << 32;
}

/* CRC32 as UEFI uses it for the GPT (IEEE 802.3, reflected). */
uint32_t
dt_crc32(const void *buf, size_t len)
{
	static uint32_t table[256];
	static int ready;
	const uint8_t *p = buf;
	uint32_t crc = 0xffffffffU;
	size_t i;

	if (!ready) {
		uint32_t c, n, k;

		for (n = 0; n < 256; n++) {
			c = n;
			for (k = 0; k < 8; k++)
				c = c & 1 ? 0xedb88320U ^ (c >> 1) : c >> 1;
			table[n] = c;
		}
		ready = 1;
	}
	for (i = 0; i < len; i++)
		crc = table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
	return crc ^ 0xffffffffU;
}

/* A size in bytes, as disklabel -h shows it: 878.0M, 3.9G. */
void
dt_human(uint64_t bytes, char *buf, size_t len)
{
	static const char units[] = "BKMGTPE";
	double v = (double)bytes;
	int i = 0;

	while (v >= 1024.0 && i < 6) {
		v /= 1024.0;
		i++;
	}
	if (i == 0)
		snprintf(buf, len, "%lluB", (unsigned long long)bytes);
	else
		snprintf(buf, len, "%.1f%c", v, units[i]);
}

/* A GUID in GPT byte order, as text: 824CC7A0-36A8-11E3-890A-952519AD3F61. */
void
dt_guid_text(const uint8_t *g, char *buf, size_t len)
{
	snprintf(buf, len, "%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
	    dt_le32(g), dt_le16(g + 4), dt_le16(g + 6), g[8], g[9], g[10],
	    g[11], g[12], g[13], g[14], g[15]);
}

/*
 * The disk and the partition letter of a device name: "/dev/sd1d" or
 * "sd1d" gives "sd1" and 'd'; "0123456789abcdef.d" gives the DUID.
 */
int
dt_devname(const char *s, char *disk, size_t len, int *letter)
{
	size_t n, i, dn;

	if (strncmp(s, "/dev/", 5) == 0)
		s += 5;
	n = strlen(s);
	if (n < 3 || s[n - 1] < 'a' || s[n - 1] > 'p')
		return -1;
	if (n == 18 && s[16] == '.') {
		for (i = 0; i < 16; i++)
			if (!isxdigit((unsigned char)s[i]))
				return -1;
		dn = 16;
	} else {
		for (i = 0; i < n - 1 && islower((unsigned char)s[i]); i++)
			;
		if (i == 0 || i == n - 1)
			return -1;
		for (; i < n - 1; i++)
			if (!isdigit((unsigned char)s[i]))
				return -1;
		dn = n - 1;
	}
	if (dn + 1 > len)
		return -1;
	for (i = 0; i < dn; i++)
		disk[i] = (char)tolower((unsigned char)s[i]);
	disk[dn] = '\0';
	*letter = s[n - 1];
	return 0;
}

void
dt_warn(struct dt_disk *d, const char *fmt, ...)
{
	va_list ap;

	if (d->nwarn >= DT_MAXWARN)
		return;
	va_start(ap, fmt);
	vsnprintf(d->warn[d->nwarn], DT_WARNLEN, fmt, ap);
	va_end(ap);
	d->nwarn++;
}

const char *
dt_fstype_name(int t)
{
	if (t >= 0 &&
	    (size_t)t < sizeof(fstypenames) / sizeof(fstypenames[0]) &&
	    fstypenames[t] != NULL)
		return fstypenames[t];
	return "unknown";
}

/* The name of a disk type (d_type), as disklabel(8) prints it, or NULL. */
const char *
dt_dktype_name(unsigned t)
{
	if (t < DKMAXTYPES && dktypenames[t] != NULL)
		return dktypenames[t];
	return NULL;
}

/* The FS_* number of an fstype name, case ignored, or -1. */
int
dt_fstype_parse(const char *name)
{
	size_t i;

	for (i = 0; i < sizeof(fstypenames) / sizeof(fstypenames[0]); i++)
		if (fstypenames[i] != NULL &&
		    strcasecmp(fstypenames[i], name) == 0)
			return (int)i;
	return -1;
}

const char *
dt_mbr_name(uint8_t t)
{
	switch (t) {
	case 0x00: return "unused";
	case 0x01: return "FAT12";
	case 0x04: return "FAT16 <32M";
	case 0x05: return "Extended";
	case 0x06: return "FAT16";
	case 0x07: return "NTFS/exFAT";
	case 0x0b: return "FAT32";
	case 0x0c: return "FAT32 LBA";
	case 0x0e: return "FAT16 LBA";
	case 0x0f: return "Extended LBA";
	case 0x82: return "Linux swap";
	case 0x83: return "Linux";
	case 0x85: return "Linux ext.";
	case 0x8e: return "Linux LVM";
	case 0xa5: return "FreeBSD";
	case 0xa6: return "OpenBSD";
	case 0xa9: return "NetBSD";
	case 0xee: return "EFI GPT";
	case 0xef: return "EFI System";
	case 0xfd: return "Linux RAID";
	default:   return "unknown";
	}
}

static const struct {
	const char	*guid;
	const char	*name;
} gptnames[] = {
	{ "824CC7A0-36A8-11E3-890A-952519AD3F61", "OpenBSD" },
	{ "C12A7328-F81F-11D2-BA4B-00A0C93EC93B", "EFI System" },
	{ "21686148-6449-6E6F-744E-656564454649", "BIOS boot" },
	{ "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7", "Microsoft data" },
	{ "E3C9E316-0B5C-4DB8-817D-F92DF00215AE", "Microsoft reserved" },
	{ "DE94BBA4-06D1-4D40-A16A-BFD50179D6AC", "Windows recovery" },
	{ "0FC63DAF-8483-4772-8E79-3D69D8477DE4", "Linux filesystem" },
	{ "0657FD6D-A4AB-43C4-84E5-0933C84B4F4F", "Linux swap" },
	{ "E6D6D379-F507-44C2-A23C-238F2A3DF928", "Linux LVM" },
	{ "A19D880F-05FC-4D3B-A006-743F0F84911E", "Linux RAID" },
	{ "516E7CB4-6ECF-11D6-8FF8-00022D09712B", "FreeBSD" },
	{ "83BD6B9D-7F41-11DC-BE0B-001560B84F0F", "FreeBSD boot" },
	{ "516E7CB5-6ECF-11D6-8FF8-00022D09712B", "FreeBSD swap" },
	{ "516E7CB6-6ECF-11D6-8FF8-00022D09712B", "FreeBSD UFS" },
	{ "516E7CBA-6ECF-11D6-8FF8-00022D09712B", "FreeBSD ZFS" },
	{ "49F48D5A-B10E-11DC-B99B-0019D1879648", "NetBSD FFS" },
	{ "48465300-0000-11AA-AA11-00306543ECAC", "Apple HFS+" },
	{ "7C3457EF-0000-11AA-AA11-00306543ECAC", "Apple APFS" },
};

/* The name of a GPT type, or NULL when it is not known. */
const char *
dt_gpt_name(const char *guid)
{
	size_t i;

	for (i = 0; i < sizeof(gptnames) / sizeof(gptnames[0]); i++)
		if (strcmp(gptnames[i].guid, guid) == 0)
			return gptnames[i].name;
	return NULL;
}

void
dt_strlcpy(char *dst, const char *src, size_t len)
{
	size_t n;

	if (len == 0)
		return;
	n = strlen(src);
	if (n >= len)
		n = len - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
}
