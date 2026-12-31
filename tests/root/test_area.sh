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
# test_area.sh: moves of the OpenBSD partition, with its disklabel and its
# letters (Phase 14), on a vnd(4) disk with the test build. An MBR with an
# FFS2 on a, an ext2 on d and a FAT16 on e, each with files, and
# installboot:
#   1. up: the files and the DUID are the same, the checks pass, and
#      installboot wrote biosboot again for the new place of /boot;
#   2. down by one chunk: the data for the old label sector comes from the
#      journal;
#   3. a stop after the MBR and before the disklabel: resume finish; a
#      stop just before the journal goes: installboot ran already;
#   4. a stop in the copy: resume back;
#   5. a letter mounted: refused;
#   6. a GPT with an EFI system partition: its letter stays, no
#      installboot;
#   7. RUNS (default 30) random moves, each stopped at a random point,
#      then finished or put back: the files are the same each time.
#
# Needs root (doas), and changes nothing but a vnd device, /mnt and files
# in its own temporary folder. Run it only in the test VM (plan D7), with
# DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}
runs=${RUNS:-30}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_area: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_area: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_area: $vnd is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-area.XXXXXXXXXX) || exit 1
cleanup() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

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
printf '%s\n' '# the test fstab' >"$tmp/fstab"
fail=0
n=0
name=setup
bad() {
	echo "FAIL $name: $*" >&2
	fail=$((fail + 1))
}

# apply FILE [ENV...]: answers the question with the name of the disk.
apply() {
	f=$1
	shift
	echo "$vnd" | dt "$@" -- apply "$vnd" "$f" >"$tmp/apply.out" 2>&1
}
resume() {	# resume finish|back
	echo "$vnd" | dt -- resume "$vnd" "$1" >"$tmp/resume.out" 2>&1
}
mnt() {	# mnt LETTER: read only
	case $1 in
	d)	$SU mount -r -t ext2fs "/dev/$vnd$1" /mnt ;;
	e|i)	$SU mount -r -t msdos "/dev/$vnd$1" /mnt ;;
	*)	$SU mount -r "/dev/$vnd$1" /mnt ;;
	esac
}
# sums LETTERS: the sums of the files on each, on one line.
sums() {
	for l in "$@"; do
		mnt "$l" || { echo "no mount of $l"; continue; }
		(cd /mnt && $SU sha256 -q f1 f2) | tr '\n' ' '
		$SU umount /mnt
	done
}
checks() {
	$SU fsck_ffs -f -n "/dev/r${vnd}a" >/dev/null 2>&1 ||
	    bad "fsck_ffs -f -n fails"
	$SU fsck_ext2fs -f -n "/dev/r${vnd}d" >/dev/null 2>&1 ||
	    bad "fsck_ext2fs -f -n fails"
	$SU fsck_msdos -n "/dev/r${vnd}e" >/dev/null 2>&1 ||
	    bad "fsck_msdos -n fails"
}
start() {	# the start of MBR entry 3
	$SU fdisk "$vnd" | awk '$1 ~ /^\*?3:$/ { gsub(/\[/, ""); gsub(/:/, "")
	    print $(NF-3) }'
}
offsets() {	# the bounds and the offsets of a, d and e, on one line
	$SU disklabel "$vnd" | awk '/^duid:/ { u = $2 } /^boundstart:/ { s = $2 }
	    /^boundend:/ { e = $2 } $1 == "a:" { a = $3 } $1 == "d:" { d = $3 }
	    $1 == "e:" { x = $3 } END { print u, s, e, a, d, x }'
}
# want SHIFT: the line of offsets after a move by SHIFT sectors.
want() {
	echo "$base" | awk -v s="$1" '{ print $1, $2 + s, $3 + s, $4 + s,
	    $5 + s, $6 + s }'
}
biosboot() {	# the "part offset" that installboot -n finds now
	$SU mount -r "/dev/${vnd}a" /mnt || return
	$SU installboot -n -v -r /mnt "$vnd" /usr/mdec/biosboot /mnt/boot \
	    2>&1 | sed -n 's/.*part offset \([0-9]*\);.*/\1/p'
	$SU umount /mnt
}

# The disk: 512M, MBR, the OpenBSD partition at 2048 (256M), active.
dd if=/dev/zero of="$tmp/disk.img" bs=1m count=512 2>/dev/null
$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
printf '%s\n' "init mbr" \
    "create mbr3 at=2048 size=256M type=openbsd active=yes" \
    "create a size=40M fs=ffs2" "create d size=20M fs=ext2" \
    "create e size=32M fs=fat16" "installboot" >"$tmp/make"
if ! apply "$tmp/make"; then
	bad "the disk cannot be made"
	cat "$tmp/apply.out" >&2
	exit 1
fi
for l in a d e; do
	case $l in
	d)	t="-t ext2fs" ;;
	e)	t="-t msdos" ;;
	*)	t= ;;
	esac
	# shellcheck disable=SC2086
	$SU mount $t "/dev/$vnd$l" /mnt || { bad "mount of $l fails"; exit 1; }
	$SU sh -c "echo one $l >/mnt/f1; dd if=/dev/urandom of=/mnt/f2 bs=1k \
	    count=700 2>/dev/null"
	$SU umount /mnt
done
sums0=$(sums a d e)
base=$(offsets)
[ "$(start)" = 2048 ] || bad "the entry starts at $(start), not 2048"
[ "$(biosboot)" = 2048 ] || bad "biosboot is not for 2048: $(biosboot)"

# 1. Up by 100M: installboot again.
name=up
n=$((n + 1))
echo "move mbr3 at=206848" >"$tmp/q"
apply "$tmp/q" || { bad "apply fails"; cat "$tmp/apply.out" >&2; }
[ "$(start)" = 206848 ] || bad "the entry starts at $(start)"
[ "$(offsets)" = "$(want 204800)" ] ||
    bad "the disklabel is $(offsets), not $(want 204800)"
[ "$(sums a d e)" = "$sums0" ] || bad "the files changed"
checks
grep -q 'installboot -v -r ' "$tmp/apply.out" ||
    bad "apply does not run installboot"
[ "$(biosboot)" = 206848 ] || bad "biosboot is not for 206848: $(biosboot)"
$SU test -e "$J" && bad "the journal is still there"

# 2. Down by one chunk (1M): the data for the old label sector waits in
# the journal.
name=down
n=$((n + 1))
echo "move mbr3 at=204800" >"$tmp/q"
apply "$tmp/q" || { bad "apply fails"; cat "$tmp/apply.out" >&2; }
grep -q '^   sector 206849: its data, from the journal' "$tmp/apply.out" ||
    bad "no data from the journal"
[ "$(offsets)" = "$(want 202752)" ] || bad "the disklabel is $(offsets)"
[ "$(sums a d e)" = "$sums0" ] || bad "the files changed"
checks
[ "$(biosboot)" = 204800 ] || bad "biosboot is not for 204800: $(biosboot)"

# 3. A stop after the MBR, before the disklabel: resume finish writes it.
name=stop-tables
n=$((n + 1))
echo "move mbr3 at=4096" >"$tmp/q"
apply "$tmp/q" DISKTOOL_STOP=0:o
[ "$(start)" = 4096 ] || bad "the stop was not after the MBR: $(start)"
$SU test -e "$J" || bad "no journal after the stop"
resume back && bad "back runs, though the MBR shows the new place"
grep -q 'can only be finished' "$tmp/resume.out" ||
    { bad "back does not say why"; cat "$tmp/resume.out" >&2; }
resume finish || { bad "finish fails"; cat "$tmp/resume.out" >&2; }
[ "$(offsets)" = "$(want 2048)" ] || bad "the disklabel is $(offsets)"
[ "$(sums a d e)" = "$sums0" ] || bad "the files changed"
checks
[ "$(biosboot)" = 4096 ] || bad "biosboot is not for 4096: $(biosboot)"

# 3b. A stop just before the journal goes: installboot ran already, so
# biosboot holds the new place of /boot.
name=stop-end
n=$((n + 1))
echo "move mbr3 at=6144" >"$tmp/q"
apply "$tmp/q" DISKTOOL_STOP=0:r
$SU test -e "$J" || bad "no journal after the stop"
[ "$(biosboot)" = 6144 ] || bad "biosboot is not for 6144: $(biosboot)"
resume finish || { bad "finish fails"; cat "$tmp/resume.out" >&2; }
grep -q 'the tables show the new place already' "$tmp/resume.out" ||
    bad "finish does not see the new place"
[ "$(offsets)" = "$(want 4096)" ] || bad "the disklabel is $(offsets)"
[ "$(sums a d e)" = "$sums0" ] || bad "the files changed"
echo "move mbr3 at=4096" >"$tmp/q"
apply "$tmp/q" || { bad "apply fails"; cat "$tmp/apply.out" >&2; }

# 4. A stop in the copy, then back: as before the move.
name=stop-back
n=$((n + 1))
echo "move mbr3 at=104096" >"$tmp/q"
apply "$tmp/q" DISKTOOL_STOP=5:w
$SU test -e "$J" || bad "no journal after the stop"
resume back || { bad "back fails"; cat "$tmp/resume.out" >&2; }
[ "$(start)" = 4096 ] && [ "$(offsets)" = "$(want 2048)" ] ||
    bad "the tables are not as before: $(start) $(offsets)"
[ "$(sums a d e)" = "$sums0" ] || bad "the files changed"
checks

# 5. A letter mounted: refused, and nothing changes.
name=refused
n=$((n + 1))
$SU mount -r "/dev/${vnd}a" /mnt
apply "$tmp/q" && bad "a move with a mounted is not refused"
grep -q 'a is mounted: nothing of the disk can be in use' "$tmp/apply.out" ||
    { bad "the refusal does not say why"; cat "$tmp/apply.out" >&2; }
$SU umount /mnt
[ "$(start)" = 4096 ] || bad "the entry moved"

# 6. GPT: the EFI system partition stays, with its letter; no installboot.
name=gpt
n=$((n + 1))
$SU vnconfig -u "$vnd"
dd if=/dev/zero of="$tmp/disk.img" bs=1m count=512 2>/dev/null
$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
printf '%s\n' "init gpt" "create gpt0 size=40M type=efi fs=fat16" \
    "create gpt1 size=200M type=openbsd" "create a size=40M fs=ffs2" \
    >"$tmp/make"
apply "$tmp/make" || { bad "the GPT disk cannot be made"; exit 1; }
i=$($SU ./disktool show "$vnd" | awk '/from GPT 0/ { print $1 }')
for l in a "$i"; do
	case $l in
	a)	t= ;;
	*)	t="-t msdos" ;;
	esac
	# shellcheck disable=SC2086
	$SU mount $t "/dev/$vnd$l" /mnt || { bad "mount of $l fails"; break; }
	$SU sh -c "echo one $l >/mnt/f1; dd if=/dev/urandom of=/mnt/f2 bs=1k \
	    count=300 2>/dev/null"
	$SU umount /mnt
done
gsums=$(sums a "$i")
ioff=$($SU disklabel "$vnd" | awk -v l="$i:" '$1 == l { print $3 }')
bs() {	# the start of the OpenBSD area
	$SU disklabel "$vnd" | sed -n 's/^boundstart: //p'
}
aoff() {	# a, from the start of the area
	$SU disklabel "$vnd" | awk '/^boundstart:/ { s = $2 }
	    $1 == "a:" { print $3 - s }'
}
arel=$(aoff)
echo "move gpt1 at=200000" >"$tmp/q"
apply "$tmp/q" || { bad "apply fails"; cat "$tmp/apply.out" >&2; }
grep -q 'no installboot: .* holds no biosboot' "$tmp/apply.out" ||
    bad "apply does not say why there is no installboot"
[ "$(bs)" = 200000 ] && [ "$(aoff)" = "$arel" ] ||
    bad "the area starts at $(bs), and a at $(aoff) in it"
[ "$($SU disklabel "$vnd" | awk -v l="$i:" '$1 == l { print $3 }')" = \
    "$ioff" ] || bad "$i moved"
[ "$(sums a "$i")" = "$gsums" ] || bad "the files changed"

# 7. Random moves of the OpenBSD partition of the GPT disk, each stopped
# at a random point, then finished or put back.
name=random
k=0
stops=0
while [ "$k" -lt "$runs" ]; do
	k=$((k + 1))
	n=$((n + 1))
	old=$(bs)
	# Less than a chunk (2048 sectors) or more, up or down.
	if [ $((k % 2)) -eq 0 ]; then
		s=$(jot -r 1 1 2047)
	else
		s=$(jot -r 1 2048 150000)
	fi
	[ $((k % 4)) -ge 2 ] && s=$((-s))
	new=$((old + s))
	if [ "$new" -lt 90000 ] || [ "$new" -gt 600000 ]; then
		new=$((old - s))
	fi
	points=chwsjotr
	[ "$s" -gt -2048 ] && [ "$s" -lt 2048 ] && points=cdbhwsjotr
	p=$(echo "$points" | cut -c "$(jot -r 1 1 ${#points})")
	c=$(jot -r 1 0 30)
	[ $((k % 2)) -eq 0 ] && act=back || act=finish
	echo "move gpt1 at=$new" >"$tmp/q"
	apply "$tmp/q" "DISKTOOL_STOP=$c:$p"
	w=$old
	if $SU test -e "$J"; then
		stops=$((stops + 1))
		if resume "$act"; then
			[ "$act" = finish ] && w=$new
		elif [ "$act" = back ] && grep -Eq 'can only be finished|'\
'finish only removes the journal' "$tmp/resume.out"; then
			resume finish ||
			    { bad "run $k: finish fails"; cat "$tmp/resume.out" >&2; }
			w=$new
		else
			bad "run $k ($old to $new, $c:$p): resume $act fails"
			cat "$tmp/resume.out" >&2
		fi
	elif grep -q '^   moved the data: ' "$tmp/apply.out"; then
		w=$new
	fi
	$SU test -e "$J" && bad "run $k: the journal is still there"
	got=$(bs)
	[ "$got" = "$w" ] && [ "$(aoff)" = "$arel" ] ||
	    bad "run $k ($old to $new, $c:$p, $act): the area is at $got," \
	    "not $w, and a at $(aoff) in it"
	[ "$(sums a "$i")" = "$gsums" ] ||
	    { bad "run $k ($old to $new, $c:$p, $act): the files changed"; break; }
done
$SU fsck_ffs -f -n "/dev/r${vnd}a" >/dev/null 2>&1 ||
    bad "fsck_ffs -f -n fails after the runs"

if [ "$fail" -ne 0 ]; then
	echo "test_area: $fail failures in $n tests" >&2
	exit 1
fi
echo "test_area: $n tests passed ($stops of $runs random moves stopped)"
