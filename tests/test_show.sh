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
# test_show.sh [-g]: builds each tests/images/NAME.spec into an image with
# tests/mkimg, runs "disktool show -v -f" on it, and compares the output
# with tests/golden/NAME.out. No root, no disk. With -g it writes the
# golden files instead; check them with git diff. With -k it only makes
# the images, into the folder $DISKTOOL_KEEP (for tests/root).
#
# Filesystems in the images come from makefs(8) and newfs_ext2fs -F.
set -u
cd "$(dirname "$0")/.." || exit 1
top=$(pwd)
gold=0
keep=
case ${1:-} in
-g)	gold=1 ;;
-k)	keep=${DISKTOOL_KEEP:?"-k needs DISKTOOL_KEEP"}
	mkdir -p "$keep" || exit 1 ;;
esac

tmp=$(mktemp -d /tmp/disktool-show.XXXXXXXXXX) || exit 1
trap 'rm -rf "$tmp"' 0
trap 'exit 1' 1 2 15

# Small files, and one big enough to show as used space.
mkdir "$tmp/files"
printf 'disktool test\n' >"$tmp/files/note.txt"
dd if=/dev/zero of="$tmp/files/data" bs=1k count=300 2>/dev/null

mk() {	# mk WHAT CMD...: runs CMD and stops the test when it fails
	what=$1
	shift
	if ! "$@" >"$tmp/mk.out" 2>&1; then
		echo "test_show: cannot make $what:" >&2
		cat "$tmp/mk.out" >&2
		exit 1
	fi
}
mk ffs2.img makefs -T 0 -t ffs -o version=2 -s 32m "$tmp/ffs2.img" \
    "$tmp/files"
mk ffs1.img makefs -T 0 -t ffs -o version=1 -s 32m "$tmp/ffs1.img" \
    "$tmp/files"
# A fixed volume ID (1616-1616 and 3232-3232, in decimal): with none,
# makefs makes one from the time.
mk fat16.img makefs -T 0 -t msdos \
    -o fat_type=16,volume_id=370546198,volume_label=TESTFAT16 \
    -s 32m "$tmp/fat16.img" "$tmp/files"
mk fat32.img makefs -T 0 -t msdos \
    -o fat_type=32,sectors_per_cluster=1,volume_id=842150450 \
    -o volume_label=EFISYS -s 40m "$tmp/fat32.img" "$tmp/files"
mk ext2.img newfs_ext2fs -q -F -s 65536 -v testext "$tmp/ext2.img"
# A fixed UUID (byte 104 of the superblock): newfs_ext2fs makes a random
# one, and find shows it.
half='\001\043\105\147\211\253\315\357'
printf "$half$half" | dd of="$tmp/ext2.img" bs=1 seek=1128 conv=notrunc \
    2>/dev/null

# fat-too-small: the FAT32 size field (byte 36) one sector smaller.
# od pads with zeros, which sh would read as octal: awk makes it a number.
fatsz=$(od -A n -t u4 -j 36 -N 4 "$tmp/fat32.img" | awk '{ print $1 + 0 }')
fatpoke=$(awk -v v=$((fatsz - 1)) -v at=$((64 * 512 + 36)) 'BEGIN {
	printf "%d %02x %02x %02x %02x", at, v % 256, int(v / 256) % 256,
	    int(v / 65536) % 256, int(v / 16777216) % 256 }')

fail=0
n=0
[ "$gold" -eq 1 ] && mkdir -p tests/golden
for spec in tests/images/*.spec; do
	name=$(basename "$spec" .spec)
	n=$((n + 1))
	sed "s/@FATPOKE@/$fatpoke/" "$spec" >"$tmp/$name.spec"
	if ! (cd "$tmp" && "$top/tests/mkimg" "$name.spec" "$name.img"); then
		echo "FAIL $name: mkimg" >&2
		fail=$((fail + 1))
		continue
	fi
	if [ -n "$keep" ]; then
		mv "$tmp/$name.img" "$keep/" || fail=$((fail + 1))
		continue
	fi
	./disktool show -v -f "$tmp/$name.img" 2>&1 |
	    sed "s|$tmp/||" >"$tmp/$name.out"
	# The images of lost partitions: what find shows (Phase 13).
	case $name in
	lost-*)
		for a in "" -a; do
			echo >>"$tmp/$name.out"
			./disktool find $a -f "$tmp/$name.img" 2>&1 |
			    sed "s|$tmp/||" >>"$tmp/$name.out"
		done
		;;
	esac
	if [ "$gold" -eq 1 ]; then
		cp "$tmp/$name.out" "tests/golden/$name.out" ||
		    fail=$((fail + 1))
		continue
	fi
	if ! cmp -s "$tmp/$name.out" "tests/golden/$name.out"; then
		echo "FAIL $name:" >&2
		diff -u "tests/golden/$name.out" "$tmp/$name.out" >&2
		fail=$((fail + 1))
	fi
	rm -f "$tmp/$name.img"
done

# find and apply take one disk or image. With none or two, the usage line
# comes before any disk is opened: find opened every disk, and as a user
# it said "Permission denied" and no usage.
for args in "find" "find -a" "find -f $tmp/x.img -f $tmp/y.img" "apply"; do
	./disktool $args >"$tmp/usage.out" 2>&1
	rc=$?
	if [ "$rc" -ne 2 ] || ! head -1 "$tmp/usage.out" | grep -q '^usage: '
	then
		echo "FAIL disktool $args: exit $rc, not the usage line" >&2
		cat "$tmp/usage.out" >&2
		fail=$((fail + 1))
	fi
done
if [ "$gold" -eq 1 ] || [ -n "$keep" ]; then
	[ "$fail" -eq 0 ] || exit 1
	[ -n "$keep" ] && exit 0
	echo "test_show: wrote $n golden files"
	exit 0
fi
if [ "$fail" -ne 0 ]; then
	echo "test_show: $fail of $n images differ" >&2
	exit 1
fi
echo "test_show: $n images match their golden output"
