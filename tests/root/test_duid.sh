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
# test_duid.sh: a new DUID on a vnd(4) disk, with the test build (Phase
# 10). disktool apply writes it: disklabel(8) and hw.disknames show it,
# the lines of the test fstab that named the old DUID name the new one,
# the other lines stay, and the old fstab is in the backup. With
# fstab=no, fstab stays. disktool restore puts the old DUID back. A disk
# with a partition mounted is refused (D19).
#
# Needs root (doas) and changes nothing but a vnd device, /mnt and files
# in its own temporary folder. Run it only in the test VM (plan D7), with
# DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_duid: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_duid: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_duid: $vnd is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-duid.XXXXXXXXXX) || exit 1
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

# duid: the DUID that disklabel(8) shows.
duid() {
	$SU disklabel "$vnd" | sed -n 's/^duid: //p'
}

dd if=/dev/zero of="$tmp/disk.img" bs=1m count=64 2>/dev/null
$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
printf '%s\n' "init gpt" "create gpt0 size=rest type=openbsd" \
    "create a size=16M fs=ffs2 mount=/test" >"$tmp/make"
if ! apply "$tmp/make"; then
	bad "the disk cannot be made"
	cat "$tmp/apply.out" >&2
	exit 1
fi
old=$(duid)
# Apply wrote the fstab as root: add to it as root.
printf '%s\n' "# $old.a stays in a comment" \
    "2222222222222222.a /other ffs rw 0 0" | $SU tee -a "$tmp/fstab" >/dev/null
grep -q "^$old.a /test " "$tmp/fstab" || bad "the fstab has no line of a"
cp "$tmp/fstab" "$tmp/fstab.before"

# 1. duid new: disklabel and hw.disknames show it; fstab follows it.
name=new
n=$((n + 1))
echo "duid new" >"$tmp/q1"
if ! apply "$tmp/q1"; then
	bad "apply fails"
	cat "$tmp/apply.out" >&2
fi
new=$(duid)
if [ "$new" = "$old" ] || [ -z "$new" ] ||
    ! grep -q "disklabel: duid $old to $new" "$tmp/apply.out"; then
	bad "disklabel shows $new; the steps said otherwise"
	cat "$tmp/apply.out" >&2
fi
sysctl -n hw.disknames | tr ',' '\n' | grep -q "^$vnd:$new\$" ||
    bad "hw.disknames does not show $vnd:$new"
sed "s/^$old\.a /$new.a /" "$tmp/fstab.before" >"$tmp/fstab.want"
if ! cmp -s "$tmp/fstab" "$tmp/fstab.want"; then
	bad "fstab is not as it should be"
	diff -u "$tmp/fstab.want" "$tmp/fstab" >&2
fi
b=$($SU sh -c "ls -td $tmp/backups/*/" | head -1 | sed 's,/$,,')
$SU cmp -s "$b/fstab" "$tmp/fstab.before" ||
    bad "the backup does not hold the old fstab"

# 2. disktool restore puts the old DUID back.
name=restore
n=$((n + 1))
if ! echo "$vnd" | $DT restore "$b" "$vnd" >"$tmp/restore.out" 2>&1; then
	bad "restore fails"
	cat "$tmp/restore.out" >&2
fi
[ "$(duid)" = "$old" ] || bad "after restore, the DUID is $(duid), not $old"

# 3. fstab=no: the DUID changes, fstab stays.
name=fstab-no
n=$((n + 1))
cp "$tmp/fstab" "$tmp/fstab.before"
echo "duid 0a1b2c3d4e5f6071 fstab=no" >"$tmp/q3"
if ! apply "$tmp/q3"; then
	bad "apply fails"
	cat "$tmp/apply.out" >&2
fi
[ "$(duid)" = 0a1b2c3d4e5f6071 ] || bad "the DUID is $(duid)"
cmp -s "$tmp/fstab" "$tmp/fstab.before" || bad "fstab changed"

# 4. A partition mounted: refused (D19), and nothing is written.
name=in-use
n=$((n + 1))
$SU mount "/dev/${vnd}a" /mnt || bad "mount fails"
echo "duid new" >"$tmp/q4"
if apply "$tmp/q4" || ! grep -q 'nothing in use' "$tmp/apply.out"; then
	bad "a new DUID on a disk in use is not refused"
	cat "$tmp/apply.out" >&2
fi
$SU umount /mnt
[ "$(duid)" = 0a1b2c3d4e5f6071 ] || bad "the DUID changed: $(duid)"

if [ "$fail" -ne 0 ]; then
	echo "test_duid: $fail failures in $n tests" >&2
	exit 1
fi
echo "test_duid: $n tests passed"
