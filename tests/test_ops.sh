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
# test_ops.sh [-g]: runs "disktool apply -n" with each tests/ops/NAME.ops
# on the image its first line names ("# image: NAME"), and compares the
# output, the errors and the exit status with tests/golden/ops-NAME.out.
# With -g it writes the golden files instead; check them with git diff.
# No root, no disk: apply -n writes nothing; apply writes only to copies
# of the test images.
set -u
cd "$(dirname "$0")/.." || exit 1
top=$(pwd)
gold=0
[ "${1:-}" = -g ] && gold=1

tmp=$(mktemp -d /tmp/disktool-ops.XXXXXXXXXX) || exit 1
trap 'rm -rf "$tmp"' 0
trap 'exit 1' 1 2 15
DISKTOOL_KEEP="$tmp/img" sh tests/test_show.sh -k || exit 1

fail=0
n=0
[ "$gold" -eq 1 ] && mkdir -p tests/golden
# "duid new" takes this DUID, not a random one: the output stays the same.
DISKTOOL_NEWDUID=0123456789abcdef
export DISKTOOL_NEWDUID
for ops in tests/ops/*.ops; do
	name=$(basename "$ops" .ops)
	img=$(sed -n '1s/^# image: *//p' "$ops")
	if [ -z "$img" ] || [ ! -f "$tmp/img/$img.img" ]; then
		echo "FAIL $name: the first line names no test image" >&2
		fail=$((fail + 1))
		continue
	fi
	n=$((n + 1))
	# In the folder of the images, so that the output has no temporary path.
	cp "$ops" "$tmp/img/$name.ops"
	(cd "$tmp/img" && "$top/disktool" apply -n -f "$img.img" "$name.ops" \
	    >"$tmp/$name.out" 2>&1; echo "exit $?" >>"$tmp/$name.out")
	if [ "$gold" -eq 1 ]; then
		cp "$tmp/$name.out" "tests/golden/ops-$name.out"
	elif ! cmp -s "$tmp/$name.out" "tests/golden/ops-$name.out"; then
		echo "FAIL ops-$name:" >&2
		diff -u "tests/golden/ops-$name.out" "$tmp/$name.out" >&2
		fail=$((fail + 1))
	fi
done

# apply without -n, on copies of blank.img (no root: an image).
# A "no" answer writes nothing.
cp "$tmp/img/blank.img" "$tmp/w.img"
printf '%s\n' 'init gpt' 'create gpt0 size=8M type=efi' \
    'create gpt1 size=rest type=openbsd' 'create a size=8M fs=none' \
    'create b size=4M fstype=swap' >"$tmp/tables.ops"
n=$((n + 1))
if echo no | ./disktool apply -f "$tmp/w.img" "$tmp/tables.ops" \
    >"$tmp/write.out" 2>&1 || ! grep -q 'Nothing is written' \
    "$tmp/write.out" || ! cmp -s "$tmp/img/blank.img" "$tmp/w.img"; then
	echo "FAIL apply, answer no:" >&2
	tail -3 "$tmp/write.out" >&2
	fail=$((fail + 1))
fi

# A queue that needs newfs is refused on an image, before it writes.
n=$((n + 1))
if echo w.img | ./disktool apply -f "$tmp/w.img" tests/ops/new-gpt.ops \
    >"$tmp/write.out" 2>&1 || ! grep -q 'is an image: Apply writes only' \
    "$tmp/write.out" || ! cmp -s "$tmp/img/blank.img" "$tmp/w.img"; then
	echo "FAIL apply of newfs to an image:" >&2
	tail -3 "$tmp/write.out" >&2
	fail=$((fail + 1))
fi

# Tables only: written, read back, and put back by disktool restore.
n=$((n + 1))
echo w.img | ./disktool apply -f "$tmp/w.img" "$tmp/tables.ops" \
    >"$tmp/write.out" 2>&1
rc=$?
./disktool show -f "$tmp/w.img" >"$tmp/show.out"
if [ "$rc" -ne 0 ] || [ "$(grep -c 'read back: the tables are as written' \
    "$tmp/write.out")" -ne 5 ] || ! grep -q '^  i    MSDOS  *2048 ' \
    "$tmp/show.out" || ! grep -q '^  b    swap ' "$tmp/show.out"; then
	echo "FAIL apply of tables to an image:" >&2
	cat "$tmp/write.out" "$tmp/show.out" >&2
	fail=$((fail + 1))
fi
n=$((n + 1))
dir=$(ls -d "$tmp"/w.img.disktool/*/ | head -1)
if ! echo w.img | ./disktool restore "$dir" >"$tmp/restore.out" 2>&1 ||
    ! cmp -s "$tmp/img/blank.img" "$tmp/w.img" ||
    ! grep -q '^   read back: the tables are as written$' \
    "$tmp/restore.out"; then
	echo "FAIL restore of the image:" >&2
	cat "$tmp/restore.out" >&2
	fail=$((fail + 1))
fi

# restore in the same second as the Apply that saved DIR: its own backup
# of the disk first gets DIR's name, and must take the next one. (DIR is
# unveiled read-only, so mkdir gives EACCES, not EEXIST.)
n=$((n + 1))
echo 'init gpt' >"$tmp/gpt.ops"
same=0
for i in 1 2 3 4 5; do
	echo w.img | ./disktool apply -f "$tmp/w.img" "$tmp/gpt.ops" \
	    >"$tmp/write.out" 2>&1 || break
	dir=$(ls -td "$tmp"/w.img.disktool/w.img.*/ | head -1)
	stamp=$(date -u +%Y%m%dT%H%M%SZ)
	case $dir in
	*".$stamp/"|*".$stamp."*) same=1 ;;
	esac
	echo w.img | ./disktool restore "$dir" >"$tmp/restore.out" 2>&1
	rc=$?
	[ "$same" -eq 1 ] && break
done
if [ "$same" -eq 0 ] || [ "$rc" -ne 0 ] ||
    ! cmp -s "$tmp/img/blank.img" "$tmp/w.img"; then
	echo "FAIL restore in the same second (same=$same):" >&2
	cat "$tmp/write.out" "$tmp/restore.out" >&2
	fail=$((fail + 1))
fi

# init none on an image (D27): a GPT and an MBR with no entries become
# zeros again, so the image is as blank.img; restore puts the table back.
echo 'init none' >"$tmp/none.ops"
for t in gpt mbr; do
	n=$((n + 1))
	cp "$tmp/img/blank.img" "$tmp/z.img"
	rm -rf "$tmp/z.img.disktool"
	echo "init $t" >"$tmp/t.ops"
	echo z.img | ./disktool apply -f "$tmp/z.img" "$tmp/t.ops" \
	    >"$tmp/write.out" 2>&1
	echo z.img | ./disktool apply -f "$tmp/z.img" "$tmp/none.ops" \
	    >>"$tmp/write.out" 2>&1
	rc=$?
	dir=$(ls -td "$tmp"/z.img.disktool/z.img.*/ | head -1)
	if [ "$rc" -ne 0 ] || ! cmp -s "$tmp/img/blank.img" "$tmp/z.img" ||
	    ! grep -q 'wrote zeros over sector 0' "$tmp/write.out" ||
	    ! grep -q 'read back: the tables are as written' \
	    "$tmp/write.out"; then
		echo "FAIL init none of a new $t on an image:" >&2
		cat "$tmp/write.out" >&2
		fail=$((fail + 1))
		continue
	fi
	n=$((n + 1))
	T=$(echo "$t" | tr a-z A-Z)
	if ! echo z.img | ./disktool restore "$dir" >"$tmp/restore.out" 2>&1 ||
	    ! ./disktool show -f "$tmp/z.img" | head -1 | grep -q ", $T\$"; then
		echo "FAIL restore after init none of a $t:" >&2
		cat "$tmp/restore.out" >&2
		./disktool show -f "$tmp/z.img" | head -3 >&2
		fail=$((fail + 1))
	fi
done

# A change of a primary entry on a disk with a bad chain of logical
# entries: only sector 0 changes, and the chain stays as it is.
n=$((n + 1))
cp "$tmp/img/mbr-badchain.img" "$tmp/b.img"
echo 'type mbr0 type=swap' >"$tmp/b.ops"
if ! echo b.img | ./disktool apply -f "$tmp/b.img" "$tmp/b.ops" \
    >"$tmp/b.out" 2>&1 || ! ./disktool show -f "$tmp/b.img" |
    grep -q '^  0  *82 ' || grep -q 'extended boot record' "$tmp/b.out" ||
    ! cmp -s "$tmp/img/mbr-badchain.img" "$tmp/b.img" 512 512; then
	echo "FAIL type of a primary entry with a bad chain:" >&2
	cat "$tmp/b.out" >&2
	fail=$((fail + 1))
fi

# Logical entries on an image: a delete renumbers, a create writes a new
# extended boot record, and restore puts back each sector as it was.
n=$((n + 1))
cp "$tmp/img/mbr-logical.img" "$tmp/l.img"
printf '%s\n' 'delete mbr4' 'create mbr5 size=10M type=linux fs=none' \
    >"$tmp/l.ops"
echo l.img | ./disktool apply -f "$tmp/l.img" "$tmp/l.ops" >"$tmp/l.out" 2>&1
rc=$?
dir=$(ls -d "$tmp"/l.img.disktool/*/ 2>/dev/null | head -1)
if [ "$rc" -ne 0 ] || [ "$(./disktool show -f "$tmp/l.img" |
    grep -c '^  [4-9] .* logical$')" -ne 2 ] || [ -z "$dir" ] ||
    ! echo l.img | ./disktool restore "$dir" >>"$tmp/l.out" 2>&1 ||
    ! cmp -s "$tmp/img/mbr-logical.img" "$tmp/l.img"; then
	echo "FAIL logical entries on an image, and restore:" >&2
	cat "$tmp/l.out" >&2
	fail=$((fail + 1))
fi

# A new OpenBSD entry over an old disklabel (the MBR was wiped): zeros go
# over the old one before the entry is written, and the new disklabel
# has a new DUID.
n=$((n + 1))
cp "$tmp/img/old-label.img" "$tmp/ol.img"
if ! echo ol.img | ./disktool apply -f "$tmp/ol.img" tests/ops/old-label.ops \
    >"$tmp/ol.out" 2>&1 ||
    ! grep -q 'wrote zeros over an old disklabel in sector 2049 (duid 7777777777777777)' \
    "$tmp/ol.out" || ! ./disktool show -f "$tmp/ol.img" |
    grep -q '^  duid [0-9a-f]' || ./disktool show -f "$tmp/ol.img" |
    grep -q '^  duid 7777777777777777$'; then
	echo "FAIL a new OpenBSD entry over an old disklabel:" >&2
	cat "$tmp/ol.out" >&2
	fail=$((fail + 1))
fi

# A move of raw data on an image, for real (no filesystem, so no fsck):
# the data is at the new place, and the journal is gone.
n=$((n + 1))
cp "$tmp/img/gpt-many.img" "$tmp/m.img"
dd if=/dev/urandom of="$tmp/data" bs=512 count=4096 2>/dev/null
for at in 2048 10240; do
	dd if="$tmp/data" of="$tmp/m.img" bs=512 seek=$at conv=notrunc \
	    2>/dev/null
done
want=$(sha256 -q "$tmp/data")
at() {	# at SECTOR: the checksum of 4096 sectors of m.img from SECTOR
	dd if="$tmp/m.img" bs=512 skip="$1" count=4096 2>/dev/null | sha256 -q
}
if ! echo m.img | ./disktool apply -f "$tmp/m.img" tests/ops/move-blocks.ops \
    >"$tmp/move.out" 2>&1 || [ "$(at 4096)" != "$want" ] ||
    [ "$(at 10000)" != "$want" ] || [ -e "$tmp/m.img.disktool/move.journal" ] ||
    ! ./disktool resume -f "$tmp/m.img" 2>&1 | grep -q 'No move was stopped'
then
	echo "FAIL move of raw data on an image:" >&2
	cat "$tmp/move.out" >&2
	fail=$((fail + 1))
fi

# A move of the OpenBSD partition on a copy of obsd-raw, for real (Phase
# 14): the data of its letters (no filesystem, so no fsck) and the
# disklabel follow, with the same DUID. Down by less than the data: the
# data for the old label sector waits in the journal, then goes there.
# obsd IMAGE FILE A D: Apply runs FILE; then a must start at A and d at D.
obsd() {
	n=$((n + 1))
	cp "$tmp/img/obsd-raw.img" "$tmp/o.img"
	rm -rf "$tmp/o.img.disktool"
	dd if="$tmp/data" of="$tmp/o.img" bs=512 seek=131136 conv=notrunc \
	    2>/dev/null
	dd if="$tmp/data" of="$tmp/o.img" bs=512 seek=147456 count=4096 \
	    conv=notrunc 2>/dev/null
	echo o.img | ./disktool apply -f "$tmp/o.img" "tests/ops/$1.ops" \
	    >"$tmp/obsd.out" 2>&1
	if [ "$(dd if="$tmp/o.img" bs=512 skip="$2" count=4096 2>/dev/null |
	    sha256 -q)" != "$want" ] ||
	    [ "$(dd if="$tmp/o.img" bs=512 skip="$3" count=4096 2>/dev/null |
	    sha256 -q)" != "$want" ] ||
	    [ -e "$tmp/o.img.disktool/move.journal" ] ||
	    ! ./disktool show -f "$tmp/o.img" | grep -q 'duid 6666666666666666' ||
	    ! ./disktool show -f "$tmp/o.img" | grep -Eq "^  a +4\.2BSD +$2 " ||
	    ! ./disktool show -f "$tmp/o.img" | grep -Eq "^  d +4\.2BSD +$3 "
	then
		echo "FAIL move of the OpenBSD partition: $1:" >&2
		cat "$tmp/obsd.out" >&2
		./disktool show -f "$tmp/o.img" >&2
		fail=$((fail + 1))
	fi
}
obsd move-openbsd-up 262208 278528
obsd move-openbsd-down 127040 143360
grep -q 'sector 131073: its data, from the journal' "$tmp/obsd.out" || {
	echo "FAIL move of the OpenBSD partition: no data from the journal" >&2
	cat "$tmp/obsd.out" >&2
	fail=$((fail + 1))
}

# recover on copies of the images, for real (Phase 13). rec IMAGE FILE
# WHAT: Apply runs FILE on a copy of IMAGE, r.img; then rec.out holds what
# it printed. WHAT names the check, for a failure.
rec() {
	n=$((n + 1))
	cp "$tmp/img/$1.img" "$tmp/r.img"
	rm -rf "$tmp/r.img.disktool"
	echo r.img | ./disktool apply -f "$tmp/r.img" "tests/ops/$2.ops" \
	    >"$tmp/rec.out" 2>&1
}
recfail() {
	echo "FAIL recover: $1:" >&2
	cat "$tmp/rec.out" >&2
	./disktool show -f "$tmp/r.img" >&2
	fail=$((fail + 1))
}
# The letters come back with their data. Apply writes the disklabel
# sector only (sector 65: bytes 33281 to 33792, as cmp counts them).
rec lost-letter recover-letters
if ! grep -q 'read: the ffs1 at sector 65600 is there' "$tmp/rec.out" ||
    ! grep -q 'read back: f holds the ext2, as it was' "$tmp/rec.out" ||
    [ "$(cmp -l "$tmp/img/lost-letter.img" "$tmp/r.img" |
    awk '$1 <= 33280 || $1 > 33792' | wc -l)" -ne 0 ] ||
    ! ./disktool show -f "$tmp/r.img" |
    grep -Eq '^  d +MSDOS +262208 .* fat16'; then
	recfail "the letters of lost-letter"
fi
# A filesystem that is gone before the write: Apply stops, and the image
# is as it was.
cp "$tmp/img/lost-letter.img" "$tmp/gone.img"
dd if=/dev/zero of="$tmp/gone.img" bs=512 seek=65616 count=16 \
    conv=notrunc 2>/dev/null
cp "$tmp/gone.img" "$tmp/img/lost-gone.img"
rec lost-gone recover-letters
if ! grep -q 'the ffs1 at sector 65600 is not there now (no filesystem): '\
'nothing is written' "$tmp/rec.out" || ! cmp -s "$tmp/gone.img" "$tmp/r.img"
then
	recfail "a filesystem that is gone"
fi
rm -f "$tmp/img/lost-gone.img" "$tmp/gone.img"
# The OpenBSD entry comes back, and the kernel shows its disklabel.
rec lost-openbsd recover-openbsd
if ! grep -q 'the disklabel in sector 83969 is there' "$tmp/rec.out" ||
    ! ./disktool show -f "$tmp/r.img" | grep -Eq '^  a +4\.2BSD +83968 .* ffs2'
then
	recfail "the OpenBSD entry of lost-openbsd"
fi
# A new GPT with the entries of the backup header.
rec lost-gpt recover-gpt
if ! grep -q 'the disklabel in sector 81985 is there' "$tmp/rec.out" ||
    ! ./disktool show -f "$tmp/r.img" | grep -Eq '^  0 +EFI System +64 .* fat32' ||
    ! ./disktool show -f "$tmp/r.img" | grep -Eq '^  a +4\.2BSD +81984 .* ffs2'
then
	recfail "the GPT of lost-gpt"
fi

if [ "$gold" -eq 1 ]; then
	[ "$fail" -eq 0 ] || exit 1
	echo "test_ops: wrote $((n - 13)) golden files"
	exit 0
fi
if [ "$fail" -ne 0 ]; then
	echo "test_ops: $fail of $n checks failed" >&2
	exit 1
fi
echo "test_ops: $n checks passed"
