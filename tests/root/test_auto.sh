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
# test_auto.sh: the automatic layout of disktool (src/auto.c, a copy of
# the rules of disklabel's editor.c) against disklabel -A itself, on vnd(4)
# disks of many sizes: with an MBR, a GPT, a GPT with an EFI system
# partition, and no table. vnd(4) has 512-byte sectors only; the unit
# tests cover 4096-byte sectors. disktool
# writes the tables only; then "disklabel -A" and the steps of
# "disktool apply -n" with "auto" must give the same letters, offsets,
# sizes, fstypes, fsize, bsize and mount points, for the RAM of this
# machine. The disks are sparse files: nothing but the tables is written.
#
# Needs root (doas) and changes nothing but a vnd device and files in its
# own temporary folder. Run it only in the test VM (plan D7), with
# DISKTOOL_ROOT_TESTS=yes. SIZES (in MB) can be given.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_auto: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_auto: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_auto: $vnd is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-auto.XXXXXXXXXX) || exit 1
cleanup() {
	$SU vnconfig -u "$vnd" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

DT="$SU env DISKTOOL_TEST_DISKS=$vnd DISKTOOL_BACKUPS=$tmp/backups \
DISKTOOL_FSTAB=$tmp/fstab ./disktool-test"
echo '# the test fstab' >"$tmp/fstab"
SIZES=${SIZES:-"2 8 64 701 702 1000 1600 2300 2600 3000 5000 8000 14000 \
14700 15000 20000 50000 100000 140000 300000 600000 1100000 2200000 \
6000000"}

fail=0
n=0
rows=0
bad() {
	echo "FAIL $name: $*" >&2
	fail=$((fail + 1))
}

# disklabel -A: letter size offset fstype fsize bsize mount, for the
# letters of the layout (4.2BSD and swap).
bsd_auto() {
	awk '$1 ~ /^[a-p]:$/ && ($4 == "4.2BSD" || $4 == "swap") {
		l = $1; sub(":", "", l); f = "-"; b = "-"; m = "-"
		if ($4 == "4.2BSD") { f = $5; b = $6 }
		for (i = 1; i <= NF; i++) if ($i == "#") m = $(i + 1)
		print l, $2, $3, $4, f, b, m
	}'
}
# The same from the steps of disktool apply -n.
dt_auto() {
	awk '/disklabel: add [a-p]: offset / {
		s = $0; sub(/.*add /, "", s); gsub(/[:,()]/, " ", s)
		k = split(s, w, " "); l = w[1]; f = "-"; b = "-"; m = "-"
		for (i = 2; i < k; i++) {
			if (w[i] == "offset") o = w[i + 1]
			if (w[i] == "size") z = w[i + 1]
			if (w[i] == "fstype") t = w[i + 1]
			if (w[i] == "fsize") f = w[i + 1]
			if (w[i] == "bsize") b = w[i + 1]
			if (w[i] == "for") m = w[i + 1]
		}
		print l, z, o, t, f, b, m
	}'
}

ss=512
for kind in mbr gpt gptefi none; do
	for mb in $SIZES; do
		name="$kind $mb M"
		sect=$((mb * 1048576 / ss))
		# An MBR ends before sector 2^32; an EFI partition of 260M
		# needs a larger disk.
		[ $kind = mbr ] && [ $sect -ge 4294967296 ] && continue
		[ $kind = gptefi ] && [ $mb -lt 600 ] && continue
		rm -f "$tmp/d.img"
		dd if=/dev/zero of="$tmp/d.img" bs=1m count=0 seek=$mb \
		    2>/dev/null
		$SU vnconfig "$vnd" "$tmp/d.img" || exit 1
		case $kind in
		mbr)	printf 'init mbr\ncreate mbr3 size=rest type=openbsd\n' ;;
		gpt)	printf 'init gpt\ncreate gpt0 size=rest type=openbsd\n' ;;
		gptefi)	printf 'init gpt\ncreate gpt0 size=260M type=efi\n'
			printf 'create gpt1 size=rest type=openbsd\n' ;;
		none)	: ;;
		esac >"$tmp/q"
		n=$((n + 1))
		if [ -s "$tmp/q" ] && ! echo "$vnd" | $DT apply "$vnd" \
		    "$tmp/q" >"$tmp/apply.out" 2>&1; then
			bad "the tables were not written"
			sed -n '$p' "$tmp/apply.out" >&2
			$SU vnconfig -u "$vnd"
			continue
		fi
		$SU disklabel -A "$vnd" 2>"$tmp/bsd.err" | bsd_auto \
		    >"$tmp/bsd"
		echo auto | $DT apply -n "$vnd" - >"$tmp/dt.out" 2>&1
		dt_auto <"$tmp/dt.out" >"$tmp/dt"
		rows=$((rows + $(wc -l <"$tmp/dt")))
		if ! [ -s "$tmp/bsd" ] && ! [ -s "$tmp/dt" ]; then
			# Too small for both: disktool must say why.
			grep -q 'too small for the automatic layout' \
			    "$tmp/dt.out" || bad "disktool does not refuse"
		elif ! cmp -s "$tmp/bsd" "$tmp/dt"; then
			bad "disklabel -A differs"
			diff -u "$tmp/bsd" "$tmp/dt" >&2
		fi
		$SU vnconfig -u "$vnd"
	done
done

echo "test_auto: $n disks, $rows partitions compared, $fail failures"
[ $fail -eq 0 ]
