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
# test_relabel.sh: relabel on a vnd(4) disk, with the test build (Phase
# 10). A FAT16 in a GPT entry, a FAT32 and an ext2 in the disklabel, each
# with files: disktool apply gives each a new label. Then fatlabel and
# e2label read the new labels, the checks pass, and the sums of the files
# are the same; disktool restore puts the old labels back, and the files
# stay. A mounted filesystem is refused, and so is a relabel when the tool
# is not installed (D17).
#
# Needs root (doas), fatlabel (dosfstools) and e2label (e2fsprogs), and
# changes nothing but a vnd device, /mnt and files in its own temporary
# folder. Run it only in the test VM (plan D7), with DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_relabel: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
if ! [ -x /usr/local/sbin/fatlabel ] || ! [ -x /usr/local/sbin/e2label ]
then
	echo "test_relabel: no fatlabel or e2label: skipped"
	exit 0
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_relabel: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_relabel: $vnd is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-relabel.XXXXXXXXXX) || exit 1
cleanup() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

DT="$SU env DISKTOOL_TEST_DISKS=$vnd DISKTOOL_BACKUPS=$tmp/backups \
DISKTOOL_FSTAB=$tmp/fstab ./disktool-test"
printf '%s\n' '# the test fstab' >"$tmp/fstab"
fail=0
n=0
name=setup
bad() {
	echo "FAIL $name: $*" >&2
	fail=$((fail + 1))
}

# apply FILE: answers the question with the name of the disk.
apply() {
	echo "$vnd" | $DT apply "$vnd" "$1" >"$tmp/apply.out" 2>&1
}

# mnt LETTER: mounts the filesystem of LETTER on /mnt.
mnt() {
	case $1 in
	d)	$SU mount -t ext2fs "/dev/$vnd$1" /mnt ;;
	*)	$SU mount -t msdos "/dev/$vnd$1" /mnt ;;
	esac
}

# sums LETTER: the sums of the files on LETTER.
sums() {
	mnt "$1" || { bad "mount of $1 fails"; return; }
	(cd /mnt && $SU sha256 -r f1 f2) | sort
	$SU umount /mnt
}

# labels: the labels as fatlabel and e2label read them, on one line.
labels() {
	echo "$($SU /usr/local/sbin/fatlabel "/dev/$vnd$efi" | sed 's/ *$//')" \
	    "$($SU /usr/local/sbin/fatlabel "/dev/${vnd}a" | sed 's/ *$//')" \
	    "$($SU /usr/local/sbin/e2label "/dev/${vnd}d")"
}

# The disk: FAT16 in GPT 0, FAT32 on a and ext2 on d, with files. Swap
# goes first: FAT would write over the disklabel sector.
dd if=/dev/zero of="$tmp/disk.img" bs=1m count=256 2>/dev/null
$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
printf '%s\n' "init gpt" \
    "create gpt0 size=40M type=efi fs=fat16 label=OLD16" \
    "create gpt1 size=rest type=openbsd" \
    "create b size=2M fstype=swap" \
    "create a size=80M fs=fat32 label=OLD32" \
    "create d size=40M fs=ext2 label=oldext" >"$tmp/make"
if ! apply "$tmp/make"; then
	bad "the disk cannot be made"
	cat "$tmp/apply.out" >&2
	exit 1
fi
$SU ./disktool show "$vnd" >"$tmp/show.out"
efi=$(awk '/from GPT 0/ { print $1 }' "$tmp/show.out")
if [ -z "$efi" ]; then
	bad "GPT 0 has no letter"
	cat "$tmp/show.out" >&2
	exit 1
fi
for l in "$efi" a d; do
	mnt "$l" || exit 1
	$SU dd if=/dev/random of=/mnt/f1 bs=64k count=8 2>/dev/null
	$SU dd if=/dev/random of=/mnt/f2 bs=1k count=3 2>/dev/null
	$SU umount /mnt
	sums "$l" >"$tmp/sums.$l"
done

# 1. Each kind gets a new label; the files stay.
name=relabel
n=$((n + 1))
printf '%s\n' "relabel gpt0 label=NEW16" "relabel a label=NEW32" \
    'relabel d label="new ext"' >"$tmp/q1"
if ! apply "$tmp/q1"; then
	bad "apply fails"
	cat "$tmp/apply.out" >&2
fi
if [ "$(labels)" != "NEW16 NEW32 new ext" ]; then
	bad "the labels are \"$(labels)\""
fi
if [ "$(grep -c 'read back: the label is' "$tmp/apply.out")" -ne 3 ]; then
	bad "Apply did not read each label back"
	cat "$tmp/apply.out" >&2
fi
$SU fsck_msdos -n "/dev/r$vnd$efi" >/dev/null 2>&1 || bad "fsck_msdos $efi"
$SU fsck_msdos -n "/dev/r${vnd}a" >/dev/null 2>&1 || bad "fsck_msdos a"
$SU /usr/local/sbin/e2fsck -f -n "/dev/${vnd}d" >/dev/null 2>&1 ||
    bad "e2fsck d"
for l in "$efi" a d; do
	sums "$l" | cmp -s - "$tmp/sums.$l" || bad "the files on $l changed"
done

# 2. disktool restore puts the old labels back; the files stay.
name=restore
n=$((n + 1))
b=$($SU sh -c "ls -td $tmp/backups/*/" | head -1 | sed 's,/$,,')
if ! echo "$vnd" | $DT restore "$b" "$vnd" >"$tmp/restore.out" 2>&1; then
	bad "restore fails"
	cat "$tmp/restore.out" >&2
fi
if [ "$(labels)" != "OLD16 OLD32 oldext" ]; then
	bad "after restore, the labels are \"$(labels)\""
fi
for l in "$efi" a d; do
	sums "$l" | cmp -s - "$tmp/sums.$l" || bad "the files on $l changed"
done

# 3. A mounted filesystem: Apply refuses it, and writes nothing.
name=mounted
n=$((n + 1))
mnt a
echo "relabel a label=BUSY" >"$tmp/q3"
if apply "$tmp/q3" || ! grep -q 'a is mounted' "$tmp/apply.out"; then
	bad "relabel of a mounted filesystem is not refused"
	cat "$tmp/apply.out" >&2
fi
$SU umount /mnt
[ "$(labels)" = "OLD16 OLD32 oldext" ] || bad "a label changed"

# 4. No tool: refused before anything is written (D17).
name=no-tool
n=$((n + 1))
DT="$SU env DISKTOOL_E2FSPROGS=none DISKTOOL_DOSFSTOOLS=none ${DT#"$SU env "}"
echo "relabel d label=x" >"$tmp/q4"
if apply "$tmp/q4" || ! grep -q 'install the e2fsprogs package' \
    "$tmp/apply.out"; then
	bad "relabel with no e2label is not refused"
	cat "$tmp/apply.out" >&2
fi
echo "relabel a label=X" >"$tmp/q4"
if apply "$tmp/q4" || ! grep -q 'install the dosfstools package' \
    "$tmp/apply.out"; then
	bad "relabel with no fatlabel is not refused"
	cat "$tmp/apply.out" >&2
fi
[ "$(labels)" = "OLD16 OLD32 oldext" ] || bad "a label changed"

if [ "$fail" -ne 0 ]; then
	echo "test_relabel: $fail failures in $n tests" >&2
	exit 1
fi
echo "test_relabel: $n tests passed"
