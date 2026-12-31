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
# test_find.sh: find and recover on a vnd(4) disk, with the test build
# (Phase 13). A FAT16 in a GPT entry, an FFS2 and an ext2 in letters, each
# with files. disktool apply deletes the three; disktool find shows them,
# with the lines that bring them back; disktool apply of those lines
# makes the entry and the letters again. Then the sums of the files are as
# before, and the checks pass. A filesystem whose superblock goes between
# find and Apply stops Apply, which then writes nothing.
#
# Needs root (doas), and changes nothing but a vnd device, /mnt and files
# in its own temporary folder. Run it only in the test VM (plan D7), with
# DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_find: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_find: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_find: $vnd is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-find.XXXXXXXXXX) || exit 1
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

# apply FILE: answers the question with the name of the disk.
apply() {
	echo "$vnd" | $DT apply "$vnd" "$1" >"$tmp/apply.out" 2>&1
}

# letter KIND: the letter that shows the filesystem KIND (ffs2, ext2,
# fat16), or nothing.
letter() {
	$SU ./disktool show "$vnd" |
	    awk -v k="$1" '$1 ~ /^[a-p]$/ && $6 == k { print $1; exit }'
}

# sum KIND: the sums of the files on the filesystem KIND.
sum() {
	l=$(letter "$1")
	if [ -z "$l" ]; then
		echo "no $1"
		return
	fi
	case $1 in
	ext2)	t="-t ext2fs" ;;
	fat16)	t="-t msdos" ;;
	*)	t= ;;
	esac
	# shellcheck disable=SC2086
	if ! $SU mount $t "/dev/$vnd$l" /mnt; then
		echo "no mount of $1"
		return
	fi
	(cd /mnt && $SU sha256 -q f1 f2) | tr '\n' ' '
	$SU umount /mnt
}
sums() {
	echo "$(sum fat16)/$(sum ffs2)/$(sum ext2)"
}
checks() {
	$SU fsck_msdos -n "/dev/r$vnd$(letter fat16)" >/dev/null 2>&1 ||
	    bad "fsck_msdos -n fails"
	$SU fsck_ffs -f -n "/dev/r$vnd$(letter ffs2)" >/dev/null 2>&1 ||
	    bad "fsck_ffs -f -n fails"
	$SU fsck_ext2fs -f -n "/dev/r$vnd$(letter ext2)" >/dev/null 2>&1 ||
	    bad "fsck_ext2fs -f -n fails"
}

# The disk: FAT16 in GPT 0; FFS2 on a and ext2 on d, in the OpenBSD
# partition, with a gap after a.
dd if=/dev/zero of="$tmp/disk.img" bs=1m count=320 2>/dev/null
$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
printf '%s\n' "init gpt" \
    "create gpt0 size=40M type=efi fs=fat16 label=LOST16" \
    "create gpt1 size=rest type=openbsd" \
    "create a size=64M fs=ffs2" \
    "create b size=16M fs=none fstype=swap" \
    "create d size=40M fs=ext2 label=lostext" >"$tmp/make"
if ! apply "$tmp/make"; then
	bad "the disk cannot be made"
	cat "$tmp/apply.out" >&2
	exit 1
fi
for k in fat16 ffs2 ext2; do
	l=$(letter "$k")
	case $k in
	ext2)	t="-t ext2fs" ;;
	fat16)	t="-t msdos" ;;
	*)	t= ;;
	esac
	# shellcheck disable=SC2086
	$SU mount $t "/dev/$vnd$l" /mnt || { bad "mount of $k fails"; exit 1; }
	$SU sh -c "echo one $k >/mnt/f1; dd if=/dev/urandom of=/mnt/f2 bs=1k \
	    count=300 2>/dev/null"
	$SU umount /mnt
done
sums0=$(sums)

# 1. The three entries go; find shows them, and its lines bring them back.
name=recover
n=$((n + 1))
printf '%s\n' "delete a" "delete d" "delete gpt0" >"$tmp/q1"
apply "$tmp/q1" || { bad "the delete fails"; cat "$tmp/apply.out" >&2; }
[ "$(sums)" = "no fat16/no ffs2/no ext2" ] ||
    bad "a filesystem still has its entry: $(sums)"
$DT find "$vnd" >"$tmp/find.out" 2>&1 || bad "find exits non-zero"
for k in fat16 ffs2 ext2; do
	grep -q "^  $k " "$tmp/find.out" || bad "find does not show the $k"
done
grep '^      recover ' "$tmp/find.out" | sed 's/^ *//' >"$tmp/q2"
[ "$(wc -l <"$tmp/q2")" -eq 3 ] ||
    { bad "find gives no three recover lines"; cat "$tmp/find.out" >&2; }
if ! apply "$tmp/q2"; then
	bad "the recover fails"
	cat "$tmp/apply.out" >&2
fi
[ "$(grep -c 'read back: .* holds the .*, as it was' "$tmp/apply.out")" -eq 3 ] ||
    bad "no read back of the three filesystems"
[ "$(sums)" = "$sums0" ] || bad "the files are not as they were: $(sums)"
checks
$DT find "$vnd" >"$tmp/find.out" 2>&1
grep -q ': 0 found in the free space' "$tmp/find.out" ||
    { bad "find still shows something"; cat "$tmp/find.out" >&2; }

# 2. The FFS2 goes again, and its superblocks go after find: Apply stops
# before it writes, and the tables are as they were.
name=gone
n=$((n + 1))
off=$($SU ./disktool show "$vnd" |
    awk '$1 ~ /^[a-p]$/ && $6 == "ffs2" { print $3; exit }')
echo "delete $(letter ffs2)" >"$tmp/q3"
apply "$tmp/q3" || { bad "the delete fails"; cat "$tmp/apply.out" >&2; }
$DT find "$vnd" >"$tmp/find.out" 2>&1
grep '^      recover ' "$tmp/find.out" | sed 's/^ *//' >"$tmp/q4"
[ "$(wc -l <"$tmp/q4")" -eq 1 ] ||
    { bad "find gives no recover line"; cat "$tmp/find.out" >&2; }
$SU dd if=/dev/zero of="/dev/r${vnd}c" bs=512 seek="$off" count=256 \
    2>/dev/null
$SU ./disktool show "$vnd" >"$tmp/before"
apply "$tmp/q4" && bad "the recover of a filesystem that is gone runs"
grep -q 'is not there now (no filesystem): nothing is written' \
    "$tmp/apply.out" || { bad "no refusal"; cat "$tmp/apply.out" >&2; }
$SU ./disktool show "$vnd" >"$tmp/after"
cmp -s "$tmp/before" "$tmp/after" || bad "the tables changed"

if [ "$fail" -ne 0 ]; then
	echo "test_find: $fail failures in $n tests" >&2
	exit 1
fi
echo "test_find: $n tests passed"
