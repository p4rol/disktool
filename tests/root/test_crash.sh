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
# test_crash.sh: the crash tests of a move (plan section 8), on a vnd(4)
# disk with the test build. A partition d of 16M holds random data. Each
# run moves it to a random place, by less than a chunk or by more, up or
# down, and stops disktool with SIGKILL:
#   - at a random point of a random chunk (DISKTOOL_STOP), or while the
#     journal is made, or
#   - from outside, with kill -9 after a random time, while each chunk
#     waits 20 ms (DISKTOOL_SLOW); one run in 5 is of this kind.
# Then disktool resume finishes the move or puts it back, in turn. After
# each run: the label puts d at the new place (finish) or at the old one
# (back, or a stop before the journal), the sha256 of d is the same, and
# the journal is gone. RUNS (default 400) is the number of runs: half
# finish, half put back.
#
# Needs root (doas) and changes nothing but a vnd device and files in its
# own temporary folder. Run it only in the test VM (plan D7), with
# DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_crash: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_crash: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_crash: $vnd is in use" >&2
	exit 1
fi
if pgrep -x disktool-test >/dev/null; then
	echo "test_crash: a disktool-test runs: the kill -9 runs need none" >&2
	exit 1
fi
runs=${RUNS:-400}

tmp=$(mktemp -d /tmp/disktool-crash.XXXXXXXXXX) || exit 1
cleanup() {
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
echo '# the test fstab' >"$tmp/fstab"

fail=0
bad() {
	echo "FAIL run $i ($what): $*" >&2
	fail=$((fail + 1))
}
off() {
	$SU disklabel "$vnd" | awk '$1 == "d:" { print $3 }'
}
sum() {
	$SU dd if="/dev/r${vnd}d" bs=64k 2>/dev/null | sha256 -q
}

dd if=/dev/zero of="$tmp/disk.img" bs=1m count=128 2>/dev/null || exit 1
$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
printf '%s\n' 'init gpt' 'create gpt0 size=rest type=openbsd' \
    'create d size=16M at=100000 fs=none' >"$tmp/q"
echo "$vnd" | dt -- apply "$vnd" "$tmp/q" >"$tmp/apply.out" 2>&1 ||
    { cat "$tmp/apply.out" >&2; exit 1; }
$SU dd if=/dev/random of="/dev/r${vnd}d" bs=64k 2>/dev/null
want=$(sum)
len=32768
lo=2048
hi=$(($($SU disklabel "$vnd" | sed -n 's/^boundend: //p') - len))

i=0
stops=0
kills=0
early=0
ended=0
while [ "$i" -lt "$runs" ]; do
	i=$((i + 1))
	old=$(off)
	# Less than a chunk (2048 sectors) or more, up or down, inside the
	# OpenBSD area.
	if [ $((i % 2)) -eq 0 ]; then
		s=$(jot -r 1 1 2047)
	else
		s=$(jot -r 1 2048 60000)
	fi
	[ $((i % 4)) -ge 2 ] && s=$((-s))
	new=$((old + s))
	if [ "$new" -lt "$lo" ] || [ "$new" -gt "$hi" ]; then
		new=$((old - s))
	fi
	if [ "$s" -gt -2048 ] && [ "$s" -lt 2048 ]; then
		points=cdbhwsj
	else
		points=chwsj
	fi
	k=$(jot -r 1 0 15)
	p=$(echo "$points" | cut -c "$(jot -r 1 1 ${#points})")
	[ $((i % 2)) -eq 0 ] && act=back || act=finish
	printf 'move d at=%s\n' "$new" >"$tmp/q"
	if [ $((i % 5)) -eq 0 ]; then
		what="$old to $new, kill -9, $act"
		kills=$((kills + 1))
		echo "$vnd" | dt DISKTOOL_SLOW=20 -- apply "$vnd" "$tmp/q" \
		    >"$tmp/apply.out" 2>&1 &
		sleep "0.$(jot -r 1 1 6)"
		$SU pkill -9 -x disktool-test
		wait
	else
		what="$old to $new, $k:$p, $act"
		stops=$((stops + 1))
		echo "$vnd" | dt "DISKTOOL_STOP=$k:$p" -- apply "$vnd" "$tmp/q" \
		    >"$tmp/apply.out" 2>&1
	fi
	if $SU test -e "$J"; then
		echo "$vnd" | dt -- resume "$vnd" "$act" >"$tmp/resume.out" \
		    2>&1 || { bad "resume $act fails"; cat "$tmp/resume.out" >&2; }
		[ "$act" = back ] && w=$old || w=$new
	elif grep -q '^   moved the data: ' "$tmp/apply.out"; then
		# The move ended before the stop. ("journal: removed" is
		# in the steps that Apply prints first, too.)
		w=$new
		ended=$((ended + 1))
	else
		w=$old		# stopped before the journal
		early=$((early + 1))
	fi
	$SU test -e "$J" && bad "the journal is still there"
	[ "$(off)" = "$w" ] || bad "d starts at $(off), not $w"
	[ "$(sum)" = "$want" ] || { bad "the data of d changed"; break; }
done

if [ "$fail" -ne 0 ]; then
	echo "test_crash: $fail checks failed in $i runs" >&2
	exit 1
fi
echo "test_crash: $i runs passed ($stops stops, $kills kills from" \
    "outside; $early before the journal, $ended after the move)"
