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
# test_fat.sh: FAT16 and FAT32 of many sizes, with the test build. For
# each size, disktool apply makes a new MBR with one FAT entry of that
# size; then fsck_msdos -n must pass, and disktool must show the kind that
# it made, with type 0E for FAT16 and 0C for FAT32. Sizes that newfs_msdos
# cannot make must be refused before anything is written.
#
# The sizes go on a vnd(4) disk, on a file written in full: in a sparse
# file, vnd can show the old data of deleted files (Phase 4 results). The
# file is in /tmp, for sizes up to 1G; with FAT_DIR=/usr/obj (a folder
# with room), it is there, for sizes up to the room it has. With
# FAT_DISK=sd2 (a spare disk of the test VM, never the disk of /), the
# sizes go on that disk instead, and it loses its contents; on the test
# VM, raw writes to it are slow.
#
# Needs root (doas) and changes nothing but that disk, a vnd device and
# files in its own temporary folder. Run it only in the test VM (plan D7),
# with DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_fat: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_fat: $vnd is not a vnd device" >&2; exit 1 ;;
esac
disk=${FAT_DISK:-$vnd}
dir=${FAT_DIR:-}
max=1024
if [ -n "$dir" ]; then
	max=$(($(df -k "$dir" | awk 'NR == 2 { print $4 }') / 1024 - 64))
fi
if [ "$disk" = "$vnd" ]; then
	if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
		echo "test_fat: $vnd is in use" >&2
		exit 1
	fi
else
	case $disk in
	sd[1-9]|wd[1-9]) ;;
	*)	echo "test_fat: FAT_DISK=$disk: give a spare disk such as" \
		    "sd2" >&2; exit 1 ;;
	esac
	if mount | grep -q "^/dev/$disk[a-p] " ||
	    swapctl -l 2>/dev/null | grep -q "^/dev/$disk"; then
		echo "test_fat: $disk is in use" >&2
		exit 1
	fi
	max=$(($($SU disklabel "$disk" | awk '/^total sectors:/ {
	    print $3 }') / 2048 - 1))
fi

tmp=$(mktemp -d /tmp/disktool-fat.XXXXXXXXXX) || exit 1
img=${dir:-$tmp}/disktool-fat-$$.img
cleanup() {
	[ "$disk" = "$vnd" ] && $SU vnconfig -u "$vnd" 2>/dev/null
	$SU rm -f "$img"
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

DT="$SU env DISKTOOL_TEST_DISKS=$disk DISKTOOL_BACKUPS=$tmp/backups \
DISKTOOL_FSTAB=$tmp/fstab ./disktool-test"
: >"$tmp/fstab"

fail=0
n=0
skip=0

# fat KIND MB [WORDS]: a FAT entry of MB megabytes, at sector 2048. With
# WORDS, the queue must be refused with WORDS.
fat() {
	if [ "$2" -gt "$max" ]; then
		skip=$((skip + 1))
		return
	fi
	n=$((n + 1))
	name="$1 ${2}M"
	if [ "$disk" = "$vnd" ]; then
		$SU dd if=/dev/zero of="$img" bs=1m count=$(($2 + 1)) \
		    2>/dev/null || exit 1
		$SU vnconfig "$vnd" "$img" || exit 1
	else
		# No table at all: a refused queue must leave none.
		$SU dd if=/dev/zero of="/dev/r${disk}c" bs=1m count=1 \
		    2>/dev/null || exit 1
	fi
	printf '%s\n' "init mbr" \
	    "create mbr0 size=${2}M type=msdata fs=$1" >"$tmp/q"
	echo "$disk" | $DT apply "$disk" "$tmp/q" >"$tmp/apply.out" 2>&1
	rc=$?
	case $1 in
	fat16)	type=0E ;;
	*)	type=0C ;;
	esac
	if [ $# -gt 2 ]; then
		if [ "$rc" -eq 0 ] || ! grep -q "$3" "$tmp/apply.out"; then
			echo "FAIL $name: not refused with \"$3\"" >&2
			cat "$tmp/apply.out" >&2
			fail=$((fail + 1))
		elif $SU fdisk "$disk" | grep -Eq '^ *0: ([1-9A-F].|0[1-9A-F]) '; then
			echo "FAIL $name: refused, but written" >&2
			fail=$((fail + 1))
		fi
	elif [ "$rc" -ne 0 ]; then
		echo "FAIL $name: apply exits $rc" >&2
		cat "$tmp/apply.out" >&2
		fail=$((fail + 1))
	elif ! $SU fsck_msdos -n "/dev/r${disk}i" >"$tmp/fsck.out" 2>&1; then
		echo "FAIL $name: fsck_msdos -n fails" >&2
		grep '\$ newfs_msdos' -A 2 "$tmp/apply.out" >&2
		head -5 "$tmp/fsck.out" >&2
		fail=$((fail + 1))
	elif ! $SU ./disktool show "$disk" |
	    grep -Eq "^  0 +$type .* $1( |\$)"; then
		echo "FAIL $name: disktool does not show $type with $1" >&2
		$SU ./disktool show "$disk" >&2
		fail=$((fail + 1))
	fi
	[ "$disk" = "$vnd" ] && { $SU vnconfig -u "$vnd"; $SU rm -f "$img"; }
}

for mb in 3 4 8 16 32 64 128 255 256 511 512 1023 1024 2047; do
	fat fat16 "$mb"
done
fat fat16 2 "too small for FAT16: give 3M or more"
fat fat16 2048 "too large for FAT16 (2047M at most)"
for mb in 33 34 35 64 128 259 260 261 512 1024 3072 4095 4096 8191; do
	fat fat32 "$mb"
done
fat fat32 32 "too small for FAT32: give 33M or more"

[ "$skip" -eq 0 ] ||
    echo "test_fat: $skip sizes do not fit; FAT_DIR=/usr/obj runs them"
if [ "$fail" -ne 0 ]; then
	echo "test_fat: $fail failures in $n sizes" >&2
	exit 1
fi
echo "test_fat: $n sizes passed"
