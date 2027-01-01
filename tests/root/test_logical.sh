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
# test_logical.sh: extended and logical MBR entries (Phase 15) on vnd(4)
# disks, with the test build.
#   1. A disk with no disklabel: the kernel shows a letter only for the
#      first logical entry. newfs and fsck work on it, and a filesystem
#      in the next one is refused, with no change to the disk.
#   2. A disk with the OpenBSD partition: disktool adds a letter for each
#      logical entry to the disklabel. FAT16 and ext2 in logical entries,
#      a delete that renumbers the entries after it, and moves down over
#      the entry's own extended boot record, stopped at each point
#      (DISKTOOL_STOP) and then finished or put back.
# After each step, fdisk(8) shows the entries that disktool shows (rule
# 7), the files are the same, and fsck_msdos -n passes.
#
# Needs root (doas) and changes nothing but a vnd device, /mnt and files
# in its own temporary folder. Run it only in the test VM (plan D7), with
# DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_logical: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_logical: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_logical: $vnd is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-logical.XXXXXXXXXX) || exit 1
cleanup() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

. tests/root/lib.sh

J=$tmp/journal/move.journal
dt() {	# dt ENV... -- ARGS...
	e=
	while [ "$1" != -- ]; do
		e="$e $1"
		shift
	done
	shift
	# shellcheck disable=SC2086
	$SU env "DISKTOOL_TEST_DISKS=$vnd" "DISKTOOL_BACKUPS=$tmp/backups" \
	    "DISKTOOL_FSTAB=$tmp/fstab" "DISKTOOL_JOURNAL=$J" $e \
	    ./disktool-test "$@"
}
echo '# the test fstab' >"$tmp/fstab"

fail=0
n=0
what=
bad() {
	echo "FAIL $what: $*" >&2
	fail=$((fail + 1))
}
apply() {	# apply LINE...: Apply runs the lines as a queue
	printf '%s\n' "$@" >"$tmp/q"
	echo "$vnd" | dt -- apply "$vnd" "$tmp/q" >"$tmp/apply.out" 2>&1
}
start() {	# start N: the first sector of MBR entry N
	dt -- show "$vnd" 2>/dev/null | dt_outer | awk -v n="$1" \
	    '$1 == n { print $2 }'
}
letter() {	# letter SECTOR: the letter of the disklabel at SECTOR
	$SU disklabel "$vnd" 2>/dev/null | awk -v s="$1" \
	    '$1 ~ /^[abd-p]:$/ && $3 == s { sub(":", "", $1); print $1 }'
}
fstype() {	# fstype L: msdos or ext2fs, for mount -t
	$SU disklabel "$vnd" | awk -v l="$1:" '$1 == l {
	    print ($4 == "ext2fs" ? "ext2fs" : "msdos") }'
}
fill() {	# fill L: a file of random data, and one with the letter
	$SU mount -t "$(fstype "$1")" "/dev/$vnd$1" /mnt || return 1
	$SU sh -c "dd if=/dev/urandom of=/mnt/f bs=1k count=900 \
	    2>/dev/null; echo $1 >/mnt/g"
	$SU umount /mnt
}
sums() {	# sums L: the checksums of the files in L
	$SU mount -r -t "$(fstype "$1")" "/dev/$vnd$1" /mnt || return 1
	(cd /mnt && $SU sha256 -q f g | tr '\n' ' ')
	$SU umount /mnt
}

# 1. No disklabel.
n=$((n + 1))
what="no disklabel"
dd if=/dev/zero of="$tmp/a.img" bs=1m count=512 2>/dev/null || exit 1
$SU vnconfig "$vnd" "$tmp/a.img" || exit 1
if ! apply 'init mbr' 'create mbr0 size=100M type=linux' \
    'create mbr1 size=rest type=extended' \
    'create mbr4 size=50M type=msdata fs=fat16'; then
	bad "Apply fails"
	cat "$tmp/apply.out" >&2
fi
rule7
l=$(letter "$(start 4)")
if [ -z "$l" ]; then
	bad "the kernel shows no letter for mbr4"
elif ! $SU fsck_msdos -n "/dev/r$vnd$l" >/dev/null 2>&1; then
	bad "fsck_msdos -n fails on mbr4 ($l)"
fi
n=$((n + 1))
what="no disklabel, a filesystem in mbr5"
$SU dd if="/dev/r${vnd}c" bs=64k 2>/dev/null | sha256 -q >"$tmp/before"
if apply 'create mbr5 size=60M type=linux fs=ext2' ||
    ! grep -q 'the kernel shows no letter for MBR entry 5' "$tmp/apply.out"
then
	bad "not refused"
	cat "$tmp/apply.out" >&2
fi
$SU dd if="/dev/r${vnd}c" bs=64k 2>/dev/null | sha256 -q >"$tmp/after"
cmp -s "$tmp/before" "$tmp/after" || bad "the disk changed"
n=$((n + 1))
what="no disklabel, mbr5 with no filesystem"
apply 'create mbr5 size=60M type=linux' ||
    { bad "Apply fails"; cat "$tmp/apply.out" >&2; }
rule7
$SU vnconfig -u "$vnd"

# 2. The OpenBSD partition, with a disklabel.
n=$((n + 1))
what="disklabel"
dd if=/dev/zero of="$tmp/b.img" bs=1m count=512 2>/dev/null || exit 1
$SU vnconfig "$vnd" "$tmp/b.img" || exit 1
if ! apply 'init mbr' 'create mbr3 size=100M type=openbsd active=yes' \
    'create a size=40M fs=ffs2' 'create mbr1 size=rest type=extended' \
    'create mbr4 size=50M type=msdata fs=fat16' \
    'create mbr5 size=60M type=linux fs=ext2' \
    'create mbr6 size=30M type=msdata fs=fat16'; then
	bad "Apply fails"
	cat "$tmp/apply.out" >&2
	exit 1
fi
rule7
for i in 4 5 6; do
	l=$(letter "$(start $i)")
	eval "l$i=$l"
	[ -n "$l" ] || { bad "no letter for mbr$i"; exit 1; }
	fill "$l" || bad "mbr$i ($l) cannot be mounted"
	eval "s$i=\"$(sums "$l")\""
done
# shellcheck disable=SC2154
for l in "$l4" "$l6"; do
	$SU fsck_msdos -n "/dev/r$vnd$l" >/dev/null 2>&1 ||
	    bad "fsck_msdos -n fails on $l"
done

# The ext2 entry goes: the last one is mbr5 now, with its letter and
# files.
n=$((n + 1))
what="delete mbr5"
apply 'delete mbr5' || { bad "Apply fails"; cat "$tmp/apply.out" >&2; }
rule7
[ -z "$(start 6)" ] || bad "mbr6 is still there"
# shellcheck disable=SC2154
[ "$(sums "$(letter "$(start 4)")")" = "$s4" ] || bad "the files of mbr4"
# shellcheck disable=SC2154
[ "$(sums "$(letter "$(start 5)")")" = "$s6" ] || bad "the files of mbr5"

# Moves of mbr5 down, by a piece (2048 sectors) or by less: each goes
# over the extended boot record in the sector before the entry. Each stop
# is followed by resume finish, then resume back. A stop at t or r has
# the tables written: back is refused there, and finish ends the move.
stops=0
for p in 0:c 2:d 5:b 3:h 7:w 12:s 20:j 0:t 0:r; do
	for act in finish back; do
		n=$((n + 1))
		old=$(start 5)
		case $p in
		*:d|*:b) new=$((old - 1000)) ;;	# in the journal first
		*)	new=$((old - 2048)) ;;
		esac
		what="move mbr5 $old to $new, stop $p, $act"
		printf 'move mbr5 at=%s\n' "$new" >"$tmp/q"
		echo "$vnd" | dt "DISKTOOL_STOP=$p" -- apply "$vnd" "$tmp/q" \
		    >"$tmp/apply.out" 2>&1
		grep -q "test: stopped at $p" "$tmp/apply.out" ||
		    bad "no stop at $p"
		grep -q 'waits in the journal' "$tmp/apply.out" ||
		    bad "the steps do not keep the extended boot record"
		if ! $SU test -e "$J"; then
			w=$old		# stopped before the journal
		elif echo "$vnd" | dt -- resume "$vnd" "$act" \
		    >"$tmp/resume.out" 2>&1; then
			[ "$act" = back ] && w=$old || w=$new
		elif [ "$act" = back ] && { [ "$p" = 0:t ] ||
		    [ "$p" = 0:r ]; }; then
			echo "$vnd" | dt -- resume "$vnd" finish \
			    >"$tmp/resume.out" 2>&1 ||
			    { bad "resume finish fails"
			    cat "$tmp/resume.out" >&2; }
			w=$new
		else
			bad "resume $act fails"
			cat "$tmp/resume.out" >&2
			w=
		fi
		stops=$((stops + 1))
		$SU test -e "$J" && bad "the journal is still there"
		[ "$(start 5)" = "$w" ] || bad "mbr5 starts at $(start 5)"
		rule7
		l=$(letter "$(start 5)")
		if [ -z "$l" ]; then
			bad "the disklabel has no letter at the start of mbr5"
			break 2
		fi
		[ "$(sums "$l")" = "$s6" ] || { bad "the files changed"; break 2; }
		$SU fsck_msdos -n "/dev/r$vnd$l" >/dev/null 2>&1 ||
		    bad "fsck_msdos -n fails"
		[ "$(sums "$(letter "$(start 4)")")" = "$s4" ] ||
		    bad "the files of mbr4 changed"
	done
done

if [ "$fail" -ne 0 ]; then
	echo "test_logical: $fail of $n checks failed" >&2
	exit 1
fi
echo "test_logical: $n checks passed ($stops stopped moves)"
