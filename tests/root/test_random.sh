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
# test_random.sh [-n QUEUES] [-s SEED] [-k DIR]: random queues on a vnd(4) disk,
# with the test build (plan, section 8; gate G1). Each queue has 1 to 6
# operations, each one checked with apply -n as it is added. Then:
#   1. disktool apply writes the queue;
#   2. disktool shows the tables that apply -n showed for "after";
#   3. fdisk(8) and disklabel(8) read what disktool shows (rule 7);
#   4. each filesystem that the queue does not name keeps its checksum; a
#      moved letter keeps its data, and a copy has the data of its source
#      (after the first 8K, where the label sector may be);
#   5. fsck -n passes on each new, resized, moved or copied filesystem in
#      the disklabel, and no move leaves its journal;
#   6. disktool restore puts back the tables of before the queue. After a
#      queue that wrote filesystems (a new one, a resize, a move, a copy),
#      restore of the backup that restore made puts the tables of after
#      the queue back: the filesystems have their new sizes and places,
#      and a new one can be over an old one that the tables of before
#      show (restore puts back tables, not data).
# Now and then the disk grows by 32M, so that gpt-fix-end, area and the
# resize of the OpenBSD partition have something to do.
# fsck_ext2fs -f stops on SIGSEGV each time on many ext2 sizes (a fault of
# fsck_ext2fs: it reads past its block map), and fsck_ffs refuses the FFS2
# that makefs(8) writes in the test images ("CPG OUT OF RANGE"). When a
# check, or the fsck before a resize, stops Apply so, the disk must be as
# apply -n shows it after the operations before that one; the test counts
# these queues apart. DISKTOOL_E2FSPROGS=none: check
# uses fsck_ext2fs even when e2fsck is there.
# Half of the queues with no resize are then applied again, so that the
# disk changes from queue to queue. Every 50 queues, the disk starts again
# from one of the test images. The same SEED gives the same queues.
#
# With -k DIR, DIR/queues.log has each queue and the disk before it, and
# for each failure DIR keeps the image as it was before the apply that
# failed (fail-N.img) and the whole output of that apply (fail-N.out).
#
# Needs root (doas) and changes nothing but a vnd device and files in its
# own temporary folder. Run it only in the test VM (plan D7), with
# DISKTOOL_ROOT_TESTS=yes. 1000 queues take about 90 minutes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

queues=100
seed=$$
keep=
while getopts k:n:s: c; do
	case $c in
	k)	keep=$OPTARG ;;
	n)	queues=$OPTARG ;;
	s)	seed=$OPTARG ;;
	*)	echo "usage: test_random.sh [-n queues] [-s seed] [-k dir]" >&2
		exit 2 ;;
	esac
done
if [ -n "$keep" ] && ! mkdir -p "$keep"; then
	exit 1
fi
if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_random: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_random: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_random: $vnd is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-random.XXXXXXXXXX) || exit 1
cleanup() {
	$SU vnconfig -u "$vnd" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

DISKTOOL_KEEP="$tmp/img" sh tests/test_show.sh -k >/dev/null || exit 1
DT="$SU env DISKTOOL_TEST_DISKS=$vnd DISKTOOL_BACKUPS=$tmp/backups \
DISKTOOL_FSTAB=$tmp/fstab DISKTOOL_JOURNAL=$tmp/journal/move.journal \
DISKTOOL_E2FSPROGS=${DISKTOOL_E2FSPROGS:-} ./disktool-test"
# apply -n must see the e2fsprogs that apply sees (doas drops the
# environment).
DTN="$SU env DISKTOOL_E2FSPROGS=${DISKTOOL_E2FSPROGS:-} ./disktool apply -n"
: >"$tmp/fstab"

fail=0
name=
bad() {
	echo "FAIL $name: $*" >&2
	echo "  seed $seed; the queue:" >&2
	sed 's/^/    /' "$tmp/q" >&2
	fail=$((fail + 1))
}

# badk MESSAGE: bad, for an apply that fails; with -k, keeps its disk
# (of the first apply of the queue that fails).
badk() {
	bad "$@"
	if [ -n "$keep" ] && [ ! -e "$keep/fail-$q.img" ]; then
		cp "$tmp/pre.img" "$keep/fail-$q.img"
		cp "$tmp/apply.out" "$keep/fail-$q.out"
	fi
}

# pre: with -k, a copy of the disk before an apply, for bad.
pre() {
	[ -n "$keep" ] && cp "$tmp/disk.img" "$tmp/pre.img"
	:
}

# dt_label, bsd_label, dt_outer, bsd_outer, tables, rule7.
. tests/root/lib.sh

# A new disk: a test image, or a blank one, written in full (in a sparse
# file, vnd can show the old data of deleted files).
images="blank mbr-basic gpt-efi blank128 no-label"
fresh() {
	k=$(($1 % 5))
	set -- $images
	shift "$k"
	$SU vnconfig -u "$vnd" 2>/dev/null
	rm -f "$tmp/disk.img"
	case $1 in
	blank)	dd if=/dev/zero of="$tmp/disk.img" bs=1m count=64 ;;
	blank128) dd if=/dev/zero of="$tmp/disk.img" bs=1m count=128 ;;
	*)	dd if="$tmp/img/$1.img" of="$tmp/disk.img" bs=1m ;;
	esac 2>/dev/null || exit 1
	$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
	echo "test_random: queue $q: a new disk from $1"
}

# rnd: R is the next number (0 to 32767) of the seeded sequence. Not ksh's
# RANDOM: each fork(2) takes numbers from it, so the queues would change
# with the number of programs run (as with -k), and a SEED would not give
# the same queues again. No $(...): a subshell would not move the seed on.
rnd() {
	rseed=$(((rseed * 1103515245 + 12345) % 2147483648))
	R=$((rseed / 65536))
}

# pick WORD...: P is one of the words.
pick() {
	rnd
	shift $((R % $#))
	P=$1
}

# state: what the disk holds now, for the candidates.
state() {
	$SU ./disktool show -v "$vnd" >"$tmp/state.out"
	letters=$(dt_label <"$tmp/state.out" | awk '$1 != "c" { print $1 }')
	entries=$(dt_outer <"$tmp/state.out" | awk '{ print $1 }')
	case $(head -1 "$tmp/state.out") in
	*GPT*)	tab=gpt ;;
	*MBR*)	tab=mbr ;;
	*)	tab= ;;
	esac
}

# cand: a random operation, likely (not sure) to fit the disk.
cand() {
	pick $letters x; l=$P
	pick $entries 0; e=$P
	pick a b d e f g h j k l m n o p; free=$P
	pick 1M 2M 4M 8M 8M 16M 33M 40M rest; size=$P
	pick ffs1 ffs2 ffs2 ext2 fat16 fat32 none; fs=$P
	pick fat16 fat32 ext2 none; ofs=$P
	pick 0 1 2 3; i=$P
	pick yes no; yn=$P
	rnd; pick "" " mount=/t$R"; mnt=$P
	pick "" " repair=yes"; rep=$P
	pick 1M 4M 16M 40M rest rest 50% 90%; rs=$P
	pick 2048 4096 16384 40000 65536 100000 131072 200000; at=$P
	# A blank disk: init first, then operations for that table (init
	# runs again on a table with no entries, so it would fill the queue).
	if [ -z "$tab" ]; then
		tab=$(sed -n 's/^init //p' "$tmp/q" | tail -1)
		if [ -z "$tab" ]; then
			pick gpt mbr
			echo "init $P"
			return
		fi
	fi
	rnd
	case $((R % 30)) in
	0|1|2|3|4)
		case $fs in
		ffs*)	echo "create $free size=$size fs=$fs$mnt" ;;
		*)	echo "create $free size=$size fs=$fs" ;;
		esac ;;
	5)	echo "create $free size=$size fstype=swap" ;;
	6|7)	pick efi msdata linux openbsd
		echo "create $tab$i size=$size type=$P fs=$ofs" ;;
	8|9)	echo "delete $l" ;;
	10)	echo "delete $tab$e" ;;
	11|12)	echo "format $l fs=$fs" ;;
	13)	echo "format $tab$e fs=$ofs" ;;
	14)	echo "check $l$rep" ;;
	15)	rnd; pick /t$R none
		echo "mount $l path=$P" ;;
	16)	case $tab in
		mbr)	pick 0c 0e 83 07 a6
			echo "type mbr$e type=$P" ;;
		*)	pick efi msdata linux
			echo "type gpt$e type=$P" ;;
		esac ;;
	17)	case $tab in
		mbr)	echo "flags mbr$e active=$yn" ;;
		*)	echo "flags gpt$e bootable=$yn" ;;
		esac ;;
	18)	pick 4.2BSD swap MSDOS ext2fs
		echo "type $l fstype=$P" ;;
	19)	echo "check $tab$e" ;;
	20|21)	echo "resize $l size=$rs" ;;
	22)	echo "resize $tab$e size=$rs" ;;
	24|25)	echo "move $l at=$at" ;;
	26)	echo "move $tab$e at=$at" ;;
	27)	pick "copy $l to=$free" "copy $tab$e to=$tab$i"
		echo "$P" ;;
	23)	pick auto "auto ram=512M" "auto ram=16G"
		echo "$P" ;;
	*)	pick gpt-fix-end "area end=max"
		echo "$P" ;;
	esac
}

# make_queue: 1 to 6 operations, each one that apply -n takes.
make_queue() {
	: >"$tmp/q"
	rnd; want=$((R % 6 + 1))
	tries=0
	while [ "$(wc -l <"$tmp/q")" -lt "$want" ] && [ "$tries" -lt 40 ]; do
		tries=$((tries + 1))
		cp "$tmp/q" "$tmp/q.try"
		cand >>"$tmp/q.try"
		if $DTN "$vnd" "$tmp/q.try" \
		    >"$tmp/preview.out" 2>/dev/null; then
			cp "$tmp/q.try" "$tmp/q"
			cp "$tmp/preview.out" "$tmp/preview.ok"
		fi
	done
	[ -s "$tmp/q" ]
}

# after FILE: the tables in the "after" part of apply -n output, or in
# disktool show output, as dt_outer and dt_label give them.
after() {
	sed -n '/^The disk after the queue:/,$p' "$1" |
	    sed 's/^  new disklabel/  disklabel/' >"$tmp/after.part"
	[ -s "$tmp/after.part" ] || cp "$1" "$tmp/after.part"
	{ dt_outer <"$tmp/after.part"; echo label
	    dt_label <"$tmp/after.part" | sort; }
}

# sums: "letter offset size sha256" of each filesystem in the label. When
# the disklabel sector is in the first 8K of a partition (a at the start
# of the OpenBSD area), the sum starts after 8K: the label changes there,
# and FFS keeps out of it.
sums() {
	awk '/^  disklabel in sector/ { f = 1; ls = $4 + 0; next }
	    f && /^  [a-p] / && $1 != "c" &&
	    $6 ~ /^(ffs1|ffs2|ext2|fat12|fat16|fat32)$/ {
		print $1, $3, $4, (ls >= $3 && ls < $3 + 16) ? 1 : 0
	    }' "$1" | while read -r l o s k; do
		echo "$l $o $s $($SU dd if="/dev/r$vnd$l" bs=8k skip="$k" \
		    2>/dev/null | sha256)"
	done
}

# sums8 FILE: "letter sha256" of each filesystem in the label, after its
# first 8K (where the label sector may be, before a move or after it).
sums8() {
	awk '/^  disklabel in sector/ { f = 1; next }
	    f && /^  [a-p] / && $1 != "c" &&
	    $6 ~ /^(ffs1|ffs2|ext2|fat12|fat16|fat32)$/ { print $1 }' "$1" |
	    while read -r l; do
		echo "$l $($SU dd if="/dev/r$vnd$l" bs=8k skip=1 2>/dev/null |
		    sha256)"
	    done
}

# once LETTER: one line of the queue names LETTER (as the partition, or as
# the new partition of a copy), and no line names the MBR or GPT entry
# that the letter comes from ("from GPT 2" in the disk before the queue:
# a resize of gpt2 changes i too).
once() {
	e=$(awk -v l="$1" '/^  disklabel in sector/ { f = 1; next }
	    f && $1 == l && match($0, /from (GPT|MBR) [0-9]+/) {
		split(substr($0, RSTART, RLENGTH), w, " ")
		print tolower(w[2]) w[3]
	    }' "$tmp/before.out")
	[ "$(awk -v l="$1" -v e="$e" '$2 == l || (e != "" && $2 == e) ||
	    $0 ~ " to=" l "( |$)"' "$tmp/q.done" | wc -l)" -eq 1 ]
}

# named LETTER: the queue names LETTER, or an MBR or GPT entry.
named() {
	awk -v l="$1" '$2 == l || $2 ~ /^(mbr|gpt)/ { f = 1 }
	    END { exit !f }' "$tmp/q"
}

# known_stop: apply.out shows a check stopped by the fsck_ext2fs fault,
# or a check or resize stopped by fsck_ffs on the FFS2 of makefs, or a
# refusal before the first write of an FFS that newfs cannot make (apply
# -n does not run newfs); ndone is the number of operations that were
# done before it.
known_stop() {
	if grep -q ': newfs cannot make ffs[12] in ' "$tmp/apply.out"; then
		ndone=0
		return 0
	fi
	if grep -q '^disktool: fsck_ext2fs stops on signal 11 each time' \
	    "$tmp/apply.out"; then
		ops='check|move|copy'
	elif grep -q 'BAD SUPER BLOCK: CPG OUT OF RANGE' "$tmp/apply.out" &&
	    grep -q '^disktool: fsck_ffs exits [0-9]*: stop' "$tmp/apply.out"
	then
		ops='check|resize|move|copy'
	else
		return 1
	fi
	ndone=$(sed -n 's/^disktool: \([0-9]*\) of [0-9]* operations are done.*/\1/p' \
	    "$tmp/apply.out")
	ndone=${ndone:-0}
	sed -n "$((ndone + 1))p" "$tmp/q" | grep -Eq "^($ops) "
}

last_backup() {
	$SU sh -c "ls -td $tmp/backups/*/" | head -1 | sed 's,/$,,'
}

rseed=$((seed % 2147483648))
echo "test_random: $queues queues, seed $seed"
q=0
done=0
stopped=0
while [ "$q" -lt "$queues" ]; do
	if [ $((q % 50)) -eq 0 ]; then
		fresh "$((q / 50))"
	fi
	q=$((q + 1))
	name="queue $q"
	# Now and then the disk grows, as a VM disk does (up to 512M).
	rnd
	if [ $((R % 20)) -eq 0 ] &&
	    [ "$(stat -f %z "$tmp/disk.img")" -lt 536870912 ]; then
		$SU vnconfig -u "$vnd" &&
		    dd if=/dev/zero bs=1m count=32 2>/dev/null \
		    >>"$tmp/disk.img" && $SU vnconfig "$vnd" "$tmp/disk.img" ||
		    exit 1
		echo "test_random: queue $q: the disk grows by 32M"
	fi
	state
	if ! make_queue; then
		continue
	fi
	done=$((done + 1))
	$SU ./disktool show -v "$vnd" >"$tmp/before.out"
	sums "$tmp/before.out" >"$tmp/sums.before"
	: >"$tmp/sums8.before"
	grep -Eq '^(move|copy) [a-p] ' "$tmp/q" &&
	    sums8 "$tmp/before.out" >"$tmp/sums8.before"
	nb=$($SU sh -c "ls $tmp/backups 2>/dev/null" | wc -l)
	if [ -n "$keep" ]; then
		{ echo "queue $q:"; sed 's/^/    /' "$tmp/q"
		    sed 's/^/  | /' "$tmp/before.out"; } >>"$keep/queues.log"
	fi

	# 1. Apply.
	pre
	known=
	cp "$tmp/q" "$tmp/q.done"
	if ! echo "$vnd" | $DT apply "$vnd" "$tmp/q" >"$tmp/apply.out" 2>&1
	then
		if known_stop; then
			known=1
			stopped=$((stopped + 1))
			head -n "$ndone" "$tmp/q" >"$tmp/q.done"
		else
			badk "apply exits non-zero"
			sed 's/^/    /' "$tmp/apply.out" | tail -20 >&2
		fi
	fi
	if $SU test -e "$tmp/journal/move.journal"; then
		badk "a journal is left: the move did not end"
		echo "$vnd" | $DT resume "$vnd" finish >/dev/null 2>&1
	fi
	$SU ./disktool show -v "$vnd" >"$tmp/now.out"

	# 2. The tables are those of the preview (after a known stop, those
	# of the operations that were done: see 6).
	after "$tmp/preview.ok" >"$tmp/t.want"
	after "$tmp/now.out" >"$tmp/t.got"
	if [ -z "$known" ] && ! cmp -s "$tmp/t.want" "$tmp/t.got"; then
		bad "the disk is not as apply -n showed"
		diff -u "$tmp/t.want" "$tmp/t.got" | sed 's/^/    /' >&2
	fi
	# After a refusal before the first write, the disk is as it was.
	if [ -n "$known" ] && grep -q ': newfs cannot make ' "$tmp/apply.out"
	then
		after "$tmp/before.out" >"$tmp/t.want"
		if ! cmp -s "$tmp/t.want" "$tmp/t.got"; then
			bad "after the newfs refusal, the disk changed"
			diff -u "$tmp/t.want" "$tmp/t.got" |
			    sed 's/^/    /' >&2
		fi
	fi

	# 3. Rule 7.
	rule7

	# 4. Filesystems that the queue does not name keep their data.
	sums "$tmp/now.out" >"$tmp/sums.now"
	while read -r l o s sum; do
		named "$l" && continue
		if ! grep -q "^$l $o $s $sum\$" "$tmp/sums.now"; then
			bad "the filesystem on $l changed, and the queue" \
			    "does not name it"
		fi
	done <"$tmp/sums.before"
	# A moved letter keeps its data, and a copy has the data of its
	# source, when no other line of the queue names them.
	if [ -s "$tmp/sums8.before" ]; then
		sums8 "$tmp/now.out" >"$tmp/sums8.now"
		# From a file, not a pipe: bad must count in this shell.
		awk '$1 == "move" && $2 ~ /^[a-p]$/ { print $2, $2 }
		    $1 == "copy" && $2 ~ /^[a-p]$/ {
			for (i = 3; i <= NF; i++)
				if ($i ~ /^to=[a-p]$/) print $2, substr($i, 4)
		    }' "$tmp/q.done" >"$tmp/pairs"
		while read -r src dst; do
			once "$src" && once "$dst" || continue
			want=$(awk -v l="$src" '$1 == l { print $2 }' \
			    "$tmp/sums8.before")
			got=$(awk -v l="$dst" '$1 == l { print $2 }' \
			    "$tmp/sums8.now")
			[ -n "$want" ] || continue
			[ "$want" = "$got" ] ||
			    bad "$dst does not have the data that $src had"
		done <"$tmp/pairs"
	fi

	# 5. fsck -n on each new filesystem in the label: the last create or
	# format of a letter, if the letter is still there with that kind,
	# and the FFS letters that auto made.
	{ awk '($1 == "create" || $1 == "format") && $2 ~ /^[a-p]$/ {
		k = "ffs2"
		for (i = 3; i <= NF; i++) {
			if ($i ~ /^fs=/) k = substr($i, 4)
			else if ($i ~ /^fstype=/ && k == "ffs2") k = "-"
		}
		last[$2] = k
	    }
	    ($1 == "resize" || $1 == "move") && $2 ~ /^[a-p]$/ &&
	    !($2 in last) {
		last[$2] = "any"
	    }
	    $1 == "copy" {
		for (i = 3; i <= NF; i++)
			if ($i ~ /^to=[a-p]$/) last[substr($i, 4)] = "any"
	    }
	    $1 == "delete" { delete last[$2] }
	    END { for (l in last) print l, last[l] }' "$tmp/q.done"
	  grep -q '^auto' "$tmp/q.done" && sed -n \
	    's/.*disklabel: add \([a-p]\): offset .*fstype 4\.2BSD.*/\1 ffs2/p' \
	    "$tmp/apply.out" | sort -u; } |
	    while read -r l want; do
		k=$(awk -v l="$l" '/^  disklabel in sector/ { f = 1; next }
		    f && $1 == l { print $6 }' "$tmp/now.out")
		[ "$k" = "$want" ] || [ "$want" = any ] || continue
		dev=/dev/r$vnd$l
		case $k in
		ffs1|ffs2) p=fsck_ffs ;;
		ext2)	p=fsck_ext2fs
			# A resized ext2: e2fsck -f (resize needs e2fsprogs).
			if [ "$want" = any ]; then
				p="/usr/local/sbin/e2fsck -f"
				dev=/dev/$vnd$l
			fi ;;
		fat16|fat32) p=fsck_msdos ;;
		*)	continue ;;
		esac
		if ! $SU $p -n "$dev" >"$tmp/fsck.out" 2>&1; then
			bad "$p -n on $l fails"
			head -5 "$tmp/fsck.out" | sed 's/^/    /' >&2
		fi
	    done

	# 6. Restore, if Apply made a backup.
	na=$($SU sh -c "ls $tmp/backups 2>/dev/null" | wc -l)
	if [ "$na" -gt "$nb" ]; then
		b=$(last_backup)
		if ! echo "$vnd" | $DT restore "$b" >"$tmp/restore.out" 2>&1
		then
			bad "disktool restore $b fails"
			tail -5 "$tmp/restore.out" | sed 's/^/    /' >&2
		fi
		$SU ./disktool show -v "$vnd" >"$tmp/restored.out"
		tables "$tmp/before.out" >"$tmp/t.before"
		tables "$tmp/restored.out" >"$tmp/t.after"
		if ! cmp -s "$tmp/t.before" "$tmp/t.after"; then
			bad "restore did not put the tables back"
			diff -u "$tmp/t.before" "$tmp/t.after" |
			    sed 's/^/    /' >&2
		fi
		rule7
		# After a resize the filesystems have their new sizes, and
		# after a move their new places; a new filesystem (create,
		# format, copy, auto) can be over one that the tables of before
		# show, which a later check would then find damaged. So the
		# tables of after the queue go back (restore saved them), and
		# the disk goes on with them.
		resized=
		if grep -Eq '^(resize|move|copy|format|auto)( |$)' \
		    "$tmp/q.done" || awk '$1 == "create" && !/ fs=none/ &&
		    !/ fstype=/ { f = 1 } END { exit !f }' "$tmp/q.done"; then
			resized=1
			b=$(last_backup)
			if ! echo "$vnd" | $DT restore "$b" \
			    >"$tmp/restore.out" 2>&1; then
				bad "disktool restore of the restore fails"
				tail -5 "$tmp/restore.out" | sed 's/^/    /' >&2
			fi
			$SU ./disktool show -v "$vnd" >"$tmp/undone.out"
			tables "$tmp/now.out" >"$tmp/t.now"
			tables "$tmp/undone.out" >"$tmp/t.undone"
			if ! cmp -s "$tmp/t.now" "$tmp/t.undone"; then
				bad "restore of the restore did not put the" \
				    "tables of after the queue back"
				diff -u "$tmp/t.now" "$tmp/t.undone" |
				    sed 's/^/    /' >&2
			fi
		fi
		# After a known stop: the operations that were done, with
		# apply -n on the disk as it was, give the disk after the stop.
		if [ -n "$known" ]; then
			if [ "$ndone" -gt 0 ]; then
				$DTN "$vnd" "$tmp/q.done" \
				    >"$tmp/part.out" 2>&1 ||
				    bad "apply -n of the done operations fails"
				after "$tmp/part.out" >"$tmp/t.want"
			else
				after "$tmp/before.out" >"$tmp/t.want"
			fi
			if ! cmp -s "$tmp/t.want" "$tmp/t.got"; then
				bad "after the stop, the disk is not as the" \
				    "done operations leave it"
				diff -u "$tmp/t.want" "$tmp/t.got" |
				    sed 's/^/    /' >&2
			fi
		fi
		# Half the time, the queue again: the disk moves on.
		rnd
		if [ -z "$resized" ] && [ $((R % 2)) -eq 0 ] && pre &&
		    ! echo "$vnd" |
		    $DT apply "$vnd" "$tmp/q" >"$tmp/apply.out" 2>&1 &&
		    ! known_stop; then
			badk "apply after restore exits non-zero"
			tail -20 "$tmp/apply.out" | sed 's/^/    /' >&2
		fi
	fi
	[ $((q % 25)) -eq 0 ] &&
	    echo "test_random: $q queues, $fail failures"
done

if [ "$fail" -ne 0 ]; then
	echo "test_random: $fail failures in $done queues (seed $seed)" >&2
	exit 1
fi
echo "test_random: $done queues passed (seed $seed); $stopped stopped by" \
    "the fsck_ext2fs or makefs fault or the newfs refusal, as they should"
