#!/bin/sh
#
# Copyright (c) 2026 p4rol
#
# Permission to use, copy, modify, and distribute this software for any
# purpose with or without fee is hereby granted, provided that the above
# copyright notice and this permission notice appear in all copies.
#
# THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
# WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
# MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
# ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
# WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
# ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
# OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
#
# test_uuid.sh: uuid on a vnd(4) disk, with the test build (Phase 12). A
# FAT16 in a GPT entry, a FAT32, an ext2 of newfs_ext2fs (a copy of the
# superblock in each group) and an ext2 of mke2fs (sparse_super), each
# with files: disktool apply gives each a new UUID or volume ID. Then the
# IDs are new, each copy of a superblock has the new UUID, the labels and
# the sums of the files are the same, and the checks pass. disktool
# restore puts the old IDs back in each copy, and so does restore.sh. An
# ext2 with metadata_csum is refused (D30), and so are a mounted
# filesystem and a uuid when the tool is not installed.
#
# Needs root (doas), tune2fs, mke2fs and e2label (e2fsprogs), mlabel
# (mtools) and fatlabel (dosfstools), and changes nothing but a vnd device,
# /mnt and files in its own temporary folder. Run it only in the test VM
# (plan D7), with DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_uuid: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
for t in /usr/local/sbin/tune2fs /usr/local/sbin/mke2fs \
    /usr/local/sbin/e2label /usr/local/sbin/fatlabel /usr/local/bin/mlabel
do
	if ! [ -x "$t" ]; then
		echo "test_uuid: no $t: skipped"
		exit 0
	fi
done
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_uuid: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_uuid: $vnd is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-uuid.XXXXXXXXXX) || exit 1
cleanup() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

ENV="DISKTOOL_TEST_DISKS=$vnd DISKTOOL_BACKUPS=$tmp/backups \
DISKTOOL_FSTAB=$tmp/fstab"
DT="$SU env $ENV ./disktool-test"
printf '%s\n' '# the test fstab' >"$tmp/fstab"
fail=0
n=0
name=setup
bad() {
	echo "FAIL $name: $*" >&2
	fail=$((fail + 1))
}

# apply FILE [ENV...]: answers the question with the name of the disk.
apply() {
	f=$1
	shift
	echo "$vnd" | $SU env $ENV "$@" ./disktool-test apply "$vnd" "$f" \
	    >"$tmp/apply.out" 2>&1
}

last_backup() {
	$SU sh -c "ls -td $tmp/backups/*/" | head -1 | sed 's,/$,,'
}

# mnt LETTER: mounts the filesystem of LETTER on /mnt.
mnt() {
	case $1 in
	d|e)	$SU mount -t ext2fs "/dev/$vnd$1" /mnt ;;
	*)	$SU mount -t msdos "/dev/$vnd$1" /mnt ;;
	esac
}

# sums: the sums of the files on each filesystem, on one line.
sums() {
	for l in "$efi" a d e; do
		mnt "$l" || { bad "mount of $l fails"; continue; }
		(cd /mnt && $SU sha256 -q f1 f2) | tr '\n' ' '
		$SU umount /mnt
	done
	echo
}

# ids: the volume IDs of the FATs and the UUIDs of the ext2s, on one line.
fatid() {	# fatid LETTER OFFSET
	$SU dd if="/dev/r$vnd$1" bs=512 count=1 2>/dev/null |
	    od -A n -t x4 -j "$2" -N 4 | tr -d ' '
}
extid() {	# extid LETTER [SUPERBLOCK]: the UUID, in that copy
	if [ $# -gt 1 ]; then
		$SU /usr/local/sbin/dumpe2fs -o superblock="$2" \
		    -o blocksize=1024 -h "/dev/$vnd$1" 2>/dev/null
	else
		$SU /usr/local/sbin/tune2fs -l "/dev/$vnd$1"
	fi | sed -n 's/^Filesystem UUID: *//p'
}
ids() {
	echo "$(fatid "$efi" 39) $(fatid a 67) $(extid d) $(extid e)"
}
# copies: the UUID in two copies of the superblock of d and of e.
copies() {
	echo "$(extid d 8193) $(extid d 32769) $(extid e 8193) $(extid e 24577)"
}
labels() {
	echo "$($SU /usr/local/sbin/fatlabel "/dev/$vnd$efi" | sed 's/ *$//')" \
	    "$($SU /usr/local/sbin/fatlabel "/dev/${vnd}a" | sed 's/ *$//')" \
	    "$($SU /usr/local/sbin/e2label "/dev/${vnd}d")" \
	    "$($SU /usr/local/sbin/e2label "/dev/${vnd}e")"
}
checks() {
	for l in "$efi" a; do
		$SU fsck_msdos -n "/dev/r$vnd$l" >/dev/null 2>&1 ||
		    bad "fsck_msdos -n on $l fails"
	done
	for l in d e; do
		$SU /usr/local/sbin/e2fsck -f -n "/dev/$vnd$l" >/dev/null 2>&1 ||
		    bad "e2fsck -f -n on $l fails"
	done
}

# The disk: FAT16 in GPT 0, FAT32 on a, ext2 of newfs_ext2fs on d, ext2 of
# mke2fs on e, an ext2 with metadata_csum on f; each with files, but f.
dd if=/dev/zero of="$tmp/disk.img" bs=1m count=320 2>/dev/null
$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
printf '%s\n' "init gpt" \
    "create gpt0 size=40M type=efi fs=fat16 label=OLD16" \
    "create gpt1 size=rest type=openbsd" \
    "create a size=80M fs=fat32 label=OLD32" \
    "create d size=40M fs=ext2 label=oldext" \
    "create e size=40M fs=none fstype=ext2fs" \
    "create f size=16M fs=none fstype=ext2fs" >"$tmp/make"
if ! apply "$tmp/make"; then
	bad "the disk cannot be made"
	cat "$tmp/apply.out" >&2
	exit 1
fi
$SU /usr/local/sbin/mke2fs -q -F -t ext2 -b 1024 -L oldsparse \
    "/dev/${vnd}e" || exit 1
$SU /usr/local/sbin/mke2fs -q -F -t ext2 -b 1024 -O metadata_csum \
    "/dev/${vnd}f" || exit 1
$SU ./disktool show "$vnd" >"$tmp/show.out"
efi=$(awk '/from GPT 0/ { print $1 }' "$tmp/show.out")
if [ -z "$efi" ]; then
	bad "GPT 0 has no letter"
	cat "$tmp/show.out" >&2
	exit 1
fi
for l in "$efi" a d e; do
	mnt "$l" || { bad "mount of $l fails"; exit 1; }
	$SU sh -c "echo one $l >/mnt/f1; dd if=/dev/urandom of=/mnt/f2 bs=1k \
	    count=300 2>/dev/null"
	$SU umount /mnt
done
ids0=$(ids)
copies0=$(copies)
labels0=$(labels)
sums0=$(sums)
case $copies0 in
*"$(extid d)"*"$(extid d)"*"$(extid e)"*"$(extid e)"*) ;;
*)	bad "the copies of the superblocks do not have the UUID: $copies0" ;;
esac

# 1. A new ID for each: new, in each copy; the labels and files stay.
name=apply
n=$((n + 1))
printf '%s\n' "uuid gpt0 new" "uuid a new" "uuid d new" "uuid e new" \
    >"$tmp/q1"
if ! apply "$tmp/q1"; then
	bad "apply exits non-zero"
	cat "$tmp/apply.out" >&2
fi
ids1=$(ids)
set -- $ids0
for v in $ids1; do
	[ "$v" != "$1" ] || bad "an ID did not change: $1"
	shift
done
[ "$(grep -c 'read back: the volume ID is' "$tmp/apply.out")" -eq 2 ] ||
    bad "no read back of the two volume IDs"
[ "$(grep -c 'read back: the UUID is' "$tmp/apply.out")" -eq 2 ] ||
    bad "no read back of the two UUIDs"
set -- $ids1
[ "$(copies)" = "$3 $3 $4 $4" ] ||
    bad "the copies of the superblocks are not new: $(copies)"
[ "$(labels)" = "$labels0" ] || bad "the labels changed: $(labels)"
[ "$(sums)" = "$sums0" ] || bad "the files changed"
checks
b1=$(last_backup)
$SU grep -q '^range sb-[0-9]*-copies.bin [0-9]* [0-9]* [0-9]* [0-9]*$' \
    "$b1/sectors" || bad "no range that repeats in the backup"

# 2. disktool restore: the old IDs, in each copy too.
name=restore
n=$((n + 1))
echo "$vnd" | $DT restore "$b1" >"$tmp/restore.out" 2>&1 ||
    { bad "disktool restore fails"; cat "$tmp/restore.out" >&2; }
grep -q 'pieces of .* sectors, from sector' "$tmp/restore.out" ||
    bad "restore names no range that repeats"
[ "$(ids)" = "$ids0" ] || bad "the old IDs are not back: $(ids)"
[ "$(copies)" = "$copies0" ] ||
    bad "the old UUIDs are not back in the copies: $(copies)"
[ "$(labels)" = "$labels0" ] || bad "the labels changed: $(labels)"
[ "$(sums)" = "$sums0" ] || bad "the files changed"
checks

# 3. restore.sh does the same, with no disktool.
name=restore.sh
n=$((n + 1))
echo "uuid d new" >"$tmp/q3"
apply "$tmp/q3" || { bad "apply exits non-zero"; cat "$tmp/apply.out" >&2; }
[ "$(extid d)" != "$(echo "$ids0" | cut -d ' ' -f 3)" ] ||
    bad "the UUID of d did not change"
b3=$(last_backup)
$SU sh "$b3/restore.sh" "$vnd" >"$tmp/restore.out" 2>&1 ||
    { bad "restore.sh fails"; cat "$tmp/restore.out" >&2; }
[ "$(ids)" = "$ids0" ] || bad "the old IDs are not back: $(ids)"
[ "$(copies)" = "$copies0" ] ||
    bad "the old UUIDs are not back in the copies: $(copies)"
checks

# 4. Refusals; each leaves the disk as it is.
name=refusals
n=$((n + 1))
echo "uuid f new" >"$tmp/q4"
apply "$tmp/q4" && bad "uuid of an ext2 with metadata_csum is not refused"
grep -q 'metadata_csum' "$tmp/apply.out" ||
    { bad "the refusal does not name metadata_csum"; cat "$tmp/apply.out" >&2; }
mnt d
echo "uuid d new" >"$tmp/q4"
apply "$tmp/q4" && bad "uuid of a mounted ext2 is not refused"
grep -q 'mounted' "$tmp/apply.out" ||
    { bad "the refusal does not say mounted"; cat "$tmp/apply.out" >&2; }
$SU umount /mnt
apply "$tmp/q4" DISKTOOL_E2FSPROGS=none &&
    bad "uuid with no e2fsprogs is not refused"
grep -q 'install the e2fsprogs package' "$tmp/apply.out" ||
    { bad "the refusal does not name e2fsprogs"; cat "$tmp/apply.out" >&2; }
echo "uuid a new" >"$tmp/q4"
apply "$tmp/q4" DISKTOOL_MTOOLS=none &&
    bad "uuid with no mtools is not refused"
grep -q 'install the mtools package' "$tmp/apply.out" ||
    { bad "the refusal does not name mtools"; cat "$tmp/apply.out" >&2; }
[ "$(ids)" = "$ids0" ] || bad "a refusal changed an ID: $(ids)"

if [ "$fail" -ne 0 ]; then
	echo "test_uuid: $fail failures in $n tests" >&2
	exit 1
fi
echo "test_uuid: $n tests passed"
