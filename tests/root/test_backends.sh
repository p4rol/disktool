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
# test_backends.sh: the device backend against the image backend and the
# base tools. Each test image is attached as a vnd(4) disk; then
#   1. "disktool show -v vndN" must print what "disktool show -v -f IMAGE"
#      prints, apart from the name;
#   2. disklabel(8) must list the same partitions as disktool;
#   3. fdisk(8) must list the same MBR or GPT entries as disktool;
#   4. a filesystem mounted read-only from the vnd must show as mounted,
#      and a mount from c must mark the partitions on it as in use.
#
# Needs root (doas) and changes nothing but vnd devices and /mnt. Run it
# only in the test VM (plan D7), with DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
top=$(pwd)
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_backends: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_backends: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_backends: $vnd is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-root.XXXXXXXXXX) || exit 1
attached=0
cleanup() {
	$SU umount /mnt 2>/dev/null
	[ "$attached" -eq 1 ] && $SU vnconfig -u "$vnd" 2>/dev/null
	rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

# The images, as test_show.sh makes them.
DISKTOOL_KEEP="$tmp/img" sh tests/test_show.sh -k >/dev/null || exit 1

attach() {
	$SU vnconfig "$vnd" "$1" || return 1
	attached=1
}
detach() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd"
	attached=0
}

# Label rows of disktool show: letter offset size fstype.
dt_label() {
	awk '/^  disklabel in sector/ { f = 1; next }
	    f && /^  [a-p] / { print $1, $3, $4, $2 }'
}
# Rows of disklabel(8): letter offset size fstype.
bsd_label() {
	awk '$1 ~ /^[a-p]:$/ { sub(":", "", $1); print $1, $3, $2, $4 }'
}
# Outer rows of disktool show: index start size.
dt_outer() {
	awk '/^  (disklabel in|no disklabel)/ { exit }
	    /^  [0-9]+\*? / {
		i = $1; sub(/\*/, "", i)
		s = substr($0, 28, 12) + 0; z = substr($0, 41, 12) + 0
		print i, s, z
	    }'
}
# Entries of fdisk(8): index start size, used entries only.  fdisk prints
# the MBR, then one table for each EBR ("Offset:" lines); entry 0 of the
# EBR at table T is the logical partition T + 2, at its absolute start.
bsd_outer() {
	awk '/^Offset:/ { t++; next }
	    /^[ *]*[0-9]+: / {
		i = $1; gsub(/[*:]/, "", i); i += 0
		b = substr($0, index($0, "[") + 1); sub(/\].*/, "", b)
		split(b, c, ":"); s = c[1] + 0; z = c[2] + 0
		if (z == 0) next
		if (t > 1) { if (i != 0) next; i = t + 2 }
		print i, s, z
	    }'
}

fail=0
n=0
for img in "$tmp"/img/*.img; do
	name=$(basename "$img" .img)
	case $name in
	gpt-4k)	echo "skip $name: vnd has 512-byte sectors"; continue ;;
	esac
	n=$((n + 1))
	attach "$img" || { echo "FAIL $name: vnconfig" >&2; fail=$((fail + 1)); continue; }

	./disktool show -v -f "$img" | sed 1d >"$tmp/image.out"
	# A softraid chunk of a disk says ", not attached" when no volume
	# uses it; one of an image never does (softraid.img).
	$SU ./disktool show -v "$vnd" | sed -e 1d -e 's/, not attached//' \
	    >"$tmp/dev.out"
	if ! cmp -s "$tmp/image.out" "$tmp/dev.out"; then
		echo "FAIL $name: device and image backends differ" >&2
		diff -u "$tmp/image.out" "$tmp/dev.out" >&2
		fail=$((fail + 1))
	fi

	if grep -q '^  disklabel in sector' "$tmp/dev.out"; then
		dt_label <"$tmp/dev.out" | sort >"$tmp/dt.label"
		$SU disklabel "$vnd" 2>/dev/null | bsd_label |
		    sort >"$tmp/bsd.label"
		# A disk that has grown: the kernel gives c the size of the
		# disk, and disktool shows the c on the disk, with a warning.
		if grep -q 'before the end of the disk .*may have grown' \
		    "$tmp/dev.out"; then
			grep -v '^c ' "$tmp/dt.label" >"$tmp/l" &&
			    mv "$tmp/l" "$tmp/dt.label"
			grep -v '^c ' "$tmp/bsd.label" >"$tmp/l" &&
			    mv "$tmp/l" "$tmp/bsd.label"
		fi
		if ! cmp -s "$tmp/dt.label" "$tmp/bsd.label"; then
			echo "FAIL $name: disklabel(8) differs" >&2
			diff -u "$tmp/bsd.label" "$tmp/dt.label" >&2
			fail=$((fail + 1))
		fi
	fi

	if ! ./disktool show -f "$img" | head -1 | grep -q ', no table$'; then
		dt_outer <"$tmp/dev.out" | sort >"$tmp/dt.outer"
		$SU fdisk "$vnd" | bsd_outer | sort >"$tmp/bsd.outer"
		if ! cmp -s "$tmp/dt.outer" "$tmp/bsd.outer"; then
			echo "FAIL $name: fdisk(8) differs" >&2
			diff -u "$tmp/bsd.outer" "$tmp/dt.outer" >&2
			fail=$((fail + 1))
		fi
	fi
	detach
done

# 4. Mounts. mbr-basic: a is FFS2; whole-disk-c: the FFS2 is on c.
n=$((n + 1))
attach "$tmp/img/mbr-basic.img"
$SU mount -r "/dev/${vnd}a" /mnt
$SU ./disktool show "$vnd" >"$tmp/mount.out"
if ! grep -q '^  a .*  /mnt  *in use: mounted$' "$tmp/mount.out"; then
	echo "FAIL mount: a is not shown as mounted on /mnt" >&2
	cat "$tmp/mount.out" >&2
	fail=$((fail + 1))
fi
detach

n=$((n + 1))
attach "$tmp/img/whole-disk-c.img"
$SU mount -r "/dev/${vnd}c" /mnt
$SU ./disktool show "$vnd" >"$tmp/mountc.out"
for l in a b d e; do
	if ! grep -q "^  $l .*overlaps c, which is mounted on /mnt: writing here would destroy its data$" "$tmp/mountc.out"; then
		echo "FAIL mount c: $l is not marked as on data in use" >&2
		cat "$tmp/mountc.out" >&2
		fail=$((fail + 1))
		break
	fi
done
if ! grep -q '^  c .*  /mnt  *in use: mounted$' "$tmp/mountc.out"; then
	echo "FAIL mount c: c is not shown as mounted" >&2
	fail=$((fail + 1))
fi
detach

if [ "$fail" -ne 0 ]; then
	echo "test_backends: $fail failures in $n checks" >&2
	exit 1
fi
echo "test_backends: $n checks passed"
