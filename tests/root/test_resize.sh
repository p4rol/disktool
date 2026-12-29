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
# test_resize.sh: resize on vnd(4) disks, with the test build. Each
# filesystem holds a file of random data first. After each queue:
#   1. the data is the same, and df(1) shows the new size;
#   2. fsck -n passes (and e2fsck -f -n, when e2fsprogs is there);
#   3. fdisk(8) and disklabel(8) read the tables that disktool shows;
#   4. disktool restore puts the tables back as they were.
# Disks that grow: the image file of the vnd gets longer, then disktool
# moves the backup GPT, grows the OpenBSD partition (its area follows) and
# the last partition, with a GPT, an MBR, and a disklabel alone; the
# OpenBSD partition grows while a partition in it is mounted. ext2 tests
# need e2fsprogs (resize2fs); without it, the test checks that disktool
# refuses them.
#
# Needs root (doas) and changes nothing but vnd devices, /mnt and files in
# its own temporary folder. Run it only in the test VM (plan D7), with
# DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_resize: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_resize: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_resize: $vnd is in use" >&2
	exit 1
fi
if mount | grep -q ' on /mnt '; then
	echo "test_resize: /mnt is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-resize.XXXXXXXXXX) || exit 1
cleanup() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

E2=
[ -x /usr/local/sbin/resize2fs ] && [ -x /usr/local/sbin/e2fsck ] &&
    E2=/usr/local/sbin
DT="$SU env DISKTOOL_TEST_DISKS=$vnd DISKTOOL_BACKUPS=$tmp/backups \
DISKTOOL_FSTAB=$tmp/fstab ./disktool-test"
echo '# the test fstab' >"$tmp/fstab"

fail=0
n=0
bad() {
	echo "FAIL $name: $*" >&2
	fail=$((fail + 1))
}

# dt_label, bsd_label, dt_outer, bsd_outer, tables, rule7.
. tests/root/lib.sh

# new MB: a blank image of MB megabytes on the vnd.
new() {
	dd if=/dev/zero of="$tmp/disk.img" bs=1m count="$1" 2>/dev/null ||
	    exit 1
	$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
}
# grow MB: the image gets MB megabytes longer, as a VM disk that grows.
grow() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd" || exit 1
	dd if=/dev/zero bs=1m count="$1" 2>/dev/null >>"$tmp/disk.img" ||
	    exit 1
	$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
}
detach() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd"
}
# before: saves the tables, for restored().
before() {
	$SU ./disktool show -v "$vnd" >"$tmp/before.out"
}

# apply LINES...: a queue of LINES; the output is in apply.out.
apply() {
	printf '%s\n' "$@" >"$tmp/q"
	echo "$vnd" | $DT apply "$vnd" "$tmp/q" >"$tmp/apply.out" 2>&1
}
apply_ok() {
	if ! apply "$@"; then
		bad "apply exits non-zero: $*"
		cat "$tmp/apply.out" >&2
	fi
}

mnt() {	# mnt LETTER KIND
	if [ "$2" = ext2 ]; then
		$SU mount -t ext2fs "/dev/$vnd$1" /mnt
	else
		$SU mount "/dev/$vnd$1" /mnt
	fi
}
# put LETTER KIND: 8M of random data in a file, and its sum.
put() {
	mnt "$1" "$2" || { bad "$1 cannot be mounted"; return; }
	$SU dd if=/dev/random of=/mnt/data bs=1m count=8 2>/dev/null
	$SU sha256 -q /mnt/data >"$tmp/sum.$1"
	$SU umount /mnt
}
# same LETTER KIND MINK: the data is the same, and the filesystem has
# MINK kilobytes at least (df).
same() {
	if ! mnt "$1" "$2"; then
		bad "$1 cannot be mounted"
		return
	fi
	[ "$($SU sha256 -q /mnt/data)" = "$(cat "$tmp/sum.$1")" ] ||
	    bad "the data on $1 changed"
	k=$(df -k /mnt | awk 'NR == 2 { print $2 }')
	[ "$k" -ge "$3" ] || bad "$1 has ${k}K, not ${3}K or more"
	$SU umount /mnt
}
# ok LETTER KIND: fsck -n finds nothing. ext2 is resized only with
# e2fsprogs, so e2fsck checks it (fsck_ext2fs stops on SIGSEGV on many
# ext2 sizes: a fault of fsck_ext2fs, see test_apply.sh).
ok() {
	if [ "$2" = ext2 ]; then
		$SU "$E2/e2fsck" -f -n "/dev/$vnd$1" >"$tmp/fsck.out" 2>&1 ||
		    { bad "e2fsck -f -n on $1 fails"; cat "$tmp/fsck.out" >&2; }
	else
		$SU fsck_ffs -n "/dev/r$vnd$1" >"$tmp/fsck.out" 2>&1 ||
		    { bad "fsck_ffs -n on $1 fails"; cat "$tmp/fsck.out" >&2; }
	fi
}
# size LETTER SECTORS: disklabel(8) gives LETTER that size.
size() {
	s=$($SU disklabel "$vnd" | awk -v l="$1:" '$1 == l { print $2 }')
	[ "$s" = "$2" ] || bad "$1 has $s sectors in the label, not $2"
}
# field NAME VALUE: disklabel(8) prints "NAME: VALUE".
field() {
	v=$($SU disklabel "$vnd" | sed -n "s/^$1: //p")
	[ "$v" = "$2" ] || bad "disklabel says $1 $v, not $2"
}
# restored DIR: disktool restore of the backup in DIR puts the tables of
# before.out back.
restored() {
	echo "$vnd" | $DT restore "$1" >"$tmp/restore.out" 2>&1 ||
	    { bad "disktool restore fails"; cat "$tmp/restore.out" >&2; }
	$SU ./disktool show -v "$vnd" >"$tmp/after.out"
	tables "$tmp/before.out" >"$tmp/t.before"
	tables "$tmp/after.out" >"$tmp/t.after"
	if ! cmp -s "$tmp/t.before" "$tmp/t.after"; then
		bad "restore did not put the tables back"
		diff -u "$tmp/t.before" "$tmp/t.after" >&2
	fi
}
# The first backup of the last apply.
last_backup() {
	sed -n 's/^   backup: //p' "$tmp/apply.out" | head -1
}

# 1. Letters: FFS2 and FFS1 grow, swap gets smaller, ext2 grows and gets
# smaller; FFS cannot get smaller.
name=letters
n=$((n + 1))
new 256
apply_ok 'init gpt' 'create gpt0 size=rest type=openbsd' \
    'create a size=32M at=4096' 'create b size=16M at=200704 fs=swap' \
    'create d size=32M at=266240 fs=ext2' 'create e size=16M at=397312 fs=ffs1'
put a ffs; put d ext2; put e ffs
before
apply_ok 'resize a size=96M' 'resize b size=4M' 'resize e size=rest'
b1=$(last_backup)
rule7
size a 196608; size b 8192
same a ffs 90000; same e ffs 55000
ok a ffs; ok e ffs
grep -q '^   \$ growfs -y /dev/r'"$vnd"'a$' "$tmp/apply.out" ||
    bad "no growfs of a"
if apply 'resize a size=64M'; then
	bad "FFS got smaller"
elif ! grep -q 'no tool makes FFS smaller' "$tmp/apply.out"; then
	bad "the refusal does not say why"
	cat "$tmp/apply.out" >&2
fi
if [ -n "$E2" ]; then
	apply_ok 'resize d size=rest'
	size d 131072
	same d ext2 60000; ok d ext2
	apply_ok 'resize d size=20M'
	size d 40960
	same d ext2 18000; ok d ext2
	grep -q "resize2fs /dev/${vnd}d 20480K" "$tmp/apply.out" ||
	    bad "no resize2fs of d to 20480K"
	# The check runs before the label: with the root inode gone,
	# e2fsck -p stops, and so does the queue, with the label as it was.
	it=$($SU "$E2/dumpe2fs" "/dev/${vnd}d" 2>/dev/null |
	    sed -n 's/^  Inode table at \([0-9]*\)-.*/\1/p' | head -1)
	bs=$($SU "$E2/dumpe2fs" -h "/dev/${vnd}d" 2>/dev/null |
	    awk '/^Block size:/ { print $3 }')
	$SU dd if=/dev/zero of="/dev/r${vnd}d" bs="$bs" seek="$it" count=1 \
	    2>/dev/null
	if apply 'resize d size=30M'; then
		bad "a damaged ext2 was resized"
	elif ! grep -q 'e2fsck exits' "$tmp/apply.out" ||
	    grep -q 'wrote the label' "$tmp/apply.out"; then
		bad "Apply did not stop at e2fsck, before the label"
		cat "$tmp/apply.out" >&2
	fi
	size d 40960
else
	if apply 'resize d size=rest' ||
	    ! grep -q 'e2fsprogs package' "$tmp/apply.out"; then
		bad "ext2 resize with no e2fsprogs was not refused"
		cat "$tmp/apply.out" >&2
	fi
fi
# With e2fsprogs turned off, the same is refused.
if $SU env DISKTOOL_TEST_DISKS="$vnd" DISKTOOL_E2FSPROGS=none \
    ./disktool-test apply -n "$vnd" - <<EOF >"$tmp/n.out" 2>&1
resize d size=30M
EOF
then
	bad "DISKTOOL_E2FSPROGS=none: ext2 resize not refused"
fi
grep -q 'needs resize2fs and e2fsck' "$tmp/n.out" ||
    { bad "the refusal does not name e2fsprogs"; cat "$tmp/n.out" >&2; }
restored "$b1"
detach

# 2. A GPT disk that has grown, with a mounted the first time.
name=grown-gpt
n=$((n + 1))
new 64
apply_ok 'init gpt' 'create gpt1 size=rest type=openbsd' \
    'create a size=rest'
put a ffs
grow 64
before
grep -q 'backup GPT header is at sector 131071' "$tmp/before.out" ||
    bad "no warning of the backup GPT"
mnt a ffs
apply_ok 'gpt-fix-end' 'resize gpt1 size=rest'
b1=$(last_backup)
if apply 'resize a size=rest'; then
	bad "a mounted partition was resized"
elif ! grep -q 'a is mounted' "$tmp/apply.out"; then
	bad "the refusal does not say a is mounted"
	cat "$tmp/apply.out" >&2
fi
$SU umount /mnt
apply_ok 'resize a size=rest'
rule7
total=$($SU disklabel "$vnd" | sed -n 's/^total sectors: //p')
field boundend "$((total - 33))"
$SU fdisk "$vnd" | grep -q "Usable LBA: 34 to $((total - 34)) " ||
    { bad "fdisk does not show the new usable sectors"
    $SU fdisk "$vnd" | head -2 >&2; }
grep -q 'backup GPT header' "$tmp/show.out" &&
    bad "the backup GPT warning is still there"
same a ffs 110000; ok a ffs
restored "$b1"
detach

# 3. An MBR disk that has grown: the area and c follow the OpenBSD
# partition; ext2 is the last partition.
name=grown-mbr
n=$((n + 1))
new 64
apply_ok 'init mbr' 'create mbr3 size=rest type=openbsd' \
    'create a size=16M' 'create d size=rest fs=ext2'
put a ffs; put d ext2
grow 64
before
grep -q 'c ends at sector 131071' "$tmp/before.out" ||
    bad "no warning of c"
if [ -n "$E2" ]; then
	apply_ok 'resize mbr3 size=rest' 'resize d size=rest'
	same d ext2 100000; ok d ext2
else
	apply_ok 'resize mbr3 size=rest'
fi
b1=$(last_backup)
rule7
total=$($SU disklabel "$vnd" | sed -n 's/^total sectors: //p')
field boundend "$total"
size c "$total"
grep -q 'c ends at' "$tmp/show.out" && bad "the warning of c is still there"
same a ffs 14000; ok a ffs
restored "$b1"
detach

# 4. A disklabel with no MBR that has grown: area, then the last letter.
name=grown-label
n=$((n + 1))
new 64
apply_ok 'create a size=16M' 'create d size=rest'
put a ffs; put d ffs
grow 64
before
apply_ok 'area end=max' 'resize d size=rest'
b1=$(last_backup)
rule7
total=$($SU disklabel "$vnd" | sed -n 's/^total sectors: //p')
field boundend "$total"
size c "$total"
same d ffs 100000; ok d ffs; same a ffs 14000
restored "$b1"
detach

# 5. ext2 in a GPT entry: with no disklabel the kernel's letter follows
# the entry; with a label, the letter that disktool gave it follows.
name=entry-ext2
n=$((n + 1))
if [ -n "$E2" ]; then
	new 128
	apply_ok 'init gpt' 'create gpt0 size=16M type=linux fs=ext2'
	l=$($SU disklabel "$vnd" | awk '$4 == "ext2fs" { sub(":", "", $1);
	    print $1; exit }')
	put "$l" ext2
	before
	apply_ok 'resize gpt0 size=48M'
	b1=$(last_backup)
	rule7
	same "$l" ext2 45000; ok "$l" ext2
	apply_ok 'create gpt1 size=rest type=openbsd' 'create a size=8M'
	l=$($SU disklabel "$vnd" | awk '$4 == "ext2fs" { sub(":", "", $1);
	    print $1; exit }')
	apply_ok 'resize gpt0 size=12M'
	rule7
	size "$l" 24576
	same "$l" ext2 10000; ok "$l" ext2
	restored "$b1"
	detach
else
	echo "test_resize: no e2fsprogs: $name is skipped" >&2
fi

# 6. An FFS that fsck_ffs refuses (the FFS2 of makefs(8): "CPG OUT OF
# RANGE"): the queue stops at fsck_ffs -f -p, before the label.
name=ffs-refused
n=$((n + 1))
new 128
apply_ok 'init gpt' 'create gpt0 size=rest type=openbsd' 'create a size=32M'
mkdir "$tmp/files"
printf 'disktool test\n' >"$tmp/files/note.txt"
makefs -T 0 -t ffs -o version=2 -s 32m "$tmp/ffs2.img" "$tmp/files" \
    >/dev/null 2>&1 || { bad "makefs fails"; }
# Not its first 8K: a starts with the OpenBSD partition, and the label is
# in its second sector (FFS leaves the first 8K alone).
$SU dd if="$tmp/ffs2.img" of="/dev/r${vnd}a" bs=8k skip=1 seek=1 2>/dev/null
before
if apply 'resize a size=rest'; then
	bad "an FFS that fsck_ffs refuses was resized"
elif ! grep -q '^disktool: fsck_ffs exits [0-9]*: stop' "$tmp/apply.out" ||
    grep -q 'wrote the label' "$tmp/apply.out"; then
	bad "Apply did not stop at fsck_ffs, before the label"
	cat "$tmp/apply.out" >&2
fi
size a 65536
$SU ./disktool show -v "$vnd" >"$tmp/after.out"
tables "$tmp/before.out" >"$tmp/t.before"
tables "$tmp/after.out" >"$tmp/t.after"
cmp -s "$tmp/t.before" "$tmp/t.after" || bad "the tables changed"
detach

# 7. growfs adds whole cylinder groups only: disktool refuses a grow that
# does not reach the next group, with the size that does; at that size
# growfs grows the filesystem to the whole partition.
name=cylinder-groups
n=$((n + 1))
new 128
apply_ok 'init gpt' 'create gpt0 size=rest type=openbsd' 'create a size=32M'
put a ffs
if apply 'resize a size=33M'; then
	bad "a grow by less than a cylinder group was not refused"
fi
min=$(sed -n 's/.*a must be .* (\([0-9]*\) sectors) at least.*/\1/p' \
    "$tmp/apply.out")
if [ -z "$min" ]; then
	bad "no smallest size in the refusal"
	cat "$tmp/apply.out" >&2
else
	if apply "resize a size=$((min - 1))" ||
	    ! grep -q "($min sectors) at least" "$tmp/apply.out"; then
		bad "a grow to one sector less than $min was not refused"
	fi
	size a 65536
	apply_ok "resize a size=$min"
	size a "$min"
	grep -q 'whole cylinder groups' "$tmp/apply.out" &&
	    bad "growfs leaves part of a unused at $min sectors"
	same a ffs $((min / 2 - 2000)); ok a ffs
fi
detach

# 8. A label written on a disk that has grown, by a queue with no area
# and no resize: c covers the whole disk again (the kernel gives c that
# size), and the read back finds what Apply wrote.
name=grown-write
n=$((n + 1))
new 64
apply_ok 'create a size=16M'
grow 32
apply_ok 'create b size=1M fs=none'
rule7
total=$($SU disklabel "$vnd" | sed -n 's/^total sectors: //p')
size c "$total"
grep -q 'c covers the whole disk again' "$tmp/apply.out" ||
    bad "no step for c"
# newfs writes the label too, with the c of the kernel.
grow 32
apply_ok 'format a fs=ffs1'
rule7
total=$($SU disklabel "$vnd" | sed -n 's/^total sectors: //p')
size c "$total"
detach

if [ "$fail" -ne 0 ]; then
	echo "test_resize: $fail checks failed in $n tests" >&2
	exit 1
fi
echo "test_resize: $n tests passed${E2:+ (with e2fsprogs)}"
