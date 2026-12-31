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
# test_move.sh: move and copy on vnd(4) disks, with the test build. Each
# filesystem holds a file of random data first. After each queue:
#   1. the partitions start where the queue says, and the data is the same
#      (in the copy too);
#   2. fsck -n passes on each filesystem;
#   3. fdisk(8) and disklabel(8) read the tables that disktool shows;
#   4. the journal is gone.
# FFS2, FFS1, FAT, ext2 and swap move in letters, by less than a chunk
# and by more, up and down; a moves back onto the label sector; FAT and
# ext2 move in GPT and MBR entries; copies go to free space of the same
# disk and of another vnd. Then moves stop at each kind of point
# (DISKTOOL_STOP), and disktool resume finishes them or puts them back.
# Then the screen moves a partition (in tmux), and a new entry with no
# filesystem moves over old data that looks like one.
#
# Needs root (doas) and changes nothing but two vnd devices, /mnt and
# files in its own temporary folder. Run it only in the test VM (plan D7),
# with DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_move: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
vnd2=${VND2:-vnd1}
for v in "$vnd" "$vnd2"; do
	case $v in
	vnd[0-9]) ;;
	*)	echo "test_move: $v is not a vnd device" >&2; exit 1 ;;
	esac
	if $SU vnconfig -l 2>/dev/null | grep -q "^$v: covering"; then
		echo "test_move: $v is in use" >&2
		exit 1
	fi
done
[ "$vnd" != "$vnd2" ] || { echo "test_move: VND2 is VND" >&2; exit 1; }
if mount | grep -q ' on /mnt '; then
	echo "test_move: /mnt is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-move.XXXXXXXXXX) || exit 1
cleanup() {
	[ -n "${sock:-}" ] && tmux -L "$sock" kill-server 2>/dev/null
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd" 2>/dev/null
	$SU vnconfig -u "$vnd2" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

E2=
[ -x /usr/local/sbin/e2fsck ] && E2=/usr/local/sbin
# disktool makes the folder of the journal.
J=$tmp/journal/move.journal
STOP=
dt() {
	$SU env "DISKTOOL_TEST_DISKS=$vnd $vnd2" \
	    "DISKTOOL_BACKUPS=$tmp/backups" "DISKTOOL_FSTAB=$tmp/fstab" \
	    "DISKTOOL_JOURNAL=$J" ${STOP:+"DISKTOOL_STOP=$STOP"} \
	    ./disktool-test "$@"
}
echo '# the test fstab' >"$tmp/fstab"

fail=0
n=0
bad() {
	echo "FAIL $name: $*" >&2
	fail=$((fail + 1))
}

# dt_label, bsd_label, dt_outer, bsd_outer, tables, rule7.
. tests/root/lib.sh

new() {	# new MB [IMAGE VND]
	dd if=/dev/zero of="$tmp/${2:-disk}.img" bs=1m count="$1" \
	    2>/dev/null || exit 1
	$SU vnconfig "${3:-$vnd}" "$tmp/${2:-disk}.img" || exit 1
}
detach() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd"
	$SU vnconfig -u "$vnd2" 2>/dev/null
}

# apply LINES...: a queue of LINES for $vnd; the output is in apply.out.
apply_on() {
	disk=$1
	shift
	printf '%s\n' "$@" >"$tmp/q"
	echo "$disk" | dt apply "$disk" "$tmp/q" >"$tmp/apply.out" 2>&1
}
apply() {
	apply_on "$vnd" "$@"
}
apply_ok() {
	if ! apply "$@"; then
		bad "apply exits non-zero: $*"
		cat "$tmp/apply.out" >&2
	fi
}

# off LETTER [VND]: the offset of LETTER in disklabel(8).
off() {
	$SU disklabel "${2:-$vnd}" | awk -v l="$1:" '$1 == l { print $3 }'
}
# at LETTER SECTOR: LETTER starts at SECTOR.
at() {
	o=$(off "$1")
	[ "$o" = "$2" ] || bad "$1 starts at sector $o, not $2"
}
# start INDEX: the start of MBR or GPT entry INDEX.
start() {
	$SU ./disktool show -v "$vnd" | dt_outer |
	    awk -v i="$1" '$1 == i { print $2 }'
}
# letter FSTYPE [VND]: the first letter of that fstype.
letter() {
	$SU disklabel "${2:-$vnd}" | awk -v t="$1" '$4 == t {
	    sub(":", "", $1); print $1; exit }'
}

mnt() {	# mnt LETTER KIND [VND]
	case $2 in
	ext2)	$SU mount -t ext2fs "/dev/${3:-$vnd}$1" /mnt ;;
	fat)	$SU mount -t msdos "/dev/${3:-$vnd}$1" /mnt ;;
	*)	$SU mount "/dev/${3:-$vnd}$1" /mnt ;;
	esac
}
# put LETTER KIND: 4M of random data in a file, and its sum in sum.LETTER.
put() {
	mnt "$1" "$2" || { bad "$1 cannot be mounted"; return; }
	$SU dd if=/dev/random of=/mnt/data bs=1m count=4 2>/dev/null
	$SU sha256 -q /mnt/data >"$tmp/sum.$1"
	$SU umount /mnt
}
# same LETTER KIND [SUM [VND]]: the data is the same as in sum.SUM.
same() {
	if ! mnt "$1" "$2" "${4:-$vnd}"; then
		bad "$1 cannot be mounted"
		return
	fi
	[ "$($SU sha256 -q /mnt/data)" = "$(cat "$tmp/sum.${3:-$1}")" ] ||
	    bad "the data on $1 is not the data of ${3:-$1}"
	$SU umount /mnt
}
# ok LETTER KIND [VND]: fsck -n finds nothing.
ok() {
	dev=/dev/r${3:-$vnd}$1
	case $2 in
	ext2)	if [ -n "$E2" ]; then
			$SU "$E2/e2fsck" -f -n "/dev/${3:-$vnd}$1"
		else
			$SU fsck_ext2fs -f -n "$dev"
		fi ;;
	fat)	$SU fsck_msdos -n "$dev" ;;
	*)	$SU fsck_ffs -f -n "$dev" ;;
	esac >"$tmp/fsck.out" 2>&1 ||
	    { bad "fsck of $1 ($2) fails"; cat "$tmp/fsck.out" >&2; }
}
# gone: the journal is not there, and disktool show says nothing of it.
gone() {
	$SU test -e "$J" && bad "the journal is still there"
	dt show "$vnd" >/dev/null 2>"$tmp/show.err" ||
	    { bad "show exits non-zero"; cat "$tmp/show.err" >&2; }
}
# stopped POINT LINES...: the queue stops at POINT (DISKTOOL_STOP); then
# show exits 1 and names resume, apply refuses to start, and resume with
# no action says which part of the disk holds what.
stopped() {
	STOP=$1
	shift
	if apply "$@"; then
		bad "apply did not stop at $STOP"
		cat "$tmp/apply.out" >&2
	elif ! grep -q "test: stopped at $STOP" "$tmp/apply.out"; then
		bad "apply stops, but not at $STOP"
		cat "$tmp/apply.out" >&2
	fi
	STOP=
	$SU test -s "$J" || bad "no journal after the stop at $1"
	if dt show "$vnd" >/dev/null 2>"$tmp/show.err"; then
		bad "show exits 0 with a move stopped"
	elif ! grep -q 'disktool resume' "$tmp/show.err"; then
		bad "show does not name disktool resume"
		cat "$tmp/show.err" >&2
	fi
	if apply 'create p size=1M fs=none'; then
		bad "apply starts with a move stopped"
	elif ! grep -q 'disktool resume' "$tmp/apply.out"; then
		bad "apply does not name disktool resume"
		cat "$tmp/apply.out" >&2
	fi
	if ! dt resume >"$tmp/resume.out" 2>&1 ||
	    ! grep -q '^A move was stopped' "$tmp/resume.out"; then
		bad "resume does not say a move was stopped"
		cat "$tmp/resume.out" >&2
	fi
}
# resume ACTION [VND]: disktool resume finishes the move or puts it back.
resume() {
	if ! echo "$vnd" | dt resume ${2:+"$2"} "$1" >"$tmp/resume.out" 2>&1
	then
		bad "resume $1 exits non-zero"
		cat "$tmp/resume.out" >&2
	fi
}

# 1. Letters: each kind moves, by less than a chunk (buffered) and by
# more, up and down; swap moves in the label only; a moves back onto the
# label sector, in its first 8K.
name=letters
n=$((n + 1))
new 320
apply_ok 'init gpt' 'create gpt0 size=rest type=openbsd' \
    'create a size=32M' 'create b size=16M at=131072 fs=swap' \
    'create d size=32M at=196608 fs=ffs1' \
    'create e size=16M at=294912 fs=fat16' \
    'create f size=32M at=360448 fs=ext2'
a0=$(off a)
put a ffs; put d ffs; put e fat; put f ext2
apply_ok 'move a at=32768' 'move d at=196508' 'move e at=295912' \
    'move f at=440000' 'move b at=135168'
at a 32768; at d 196508; at e 295912; at f 440000; at b 135168
grep -q 'swap: there is no data to move' "$tmp/apply.out" ||
    bad "no swap step"
[ "$(grep -c '^   moved the data' "$tmp/apply.out")" -eq 4 ] ||
    { bad "not 4 moves of data"; cat "$tmp/apply.out" >&2; }
rule7
same a ffs; same d ffs; same e fat; same f ext2
ok a ffs; ok d ffs; ok e fat; ok f ext2
gone
apply_ok "move a at=$a0" 'move d at=167936' 'move e at=294912' \
    'move f at=360448'
at a "$a0"; at d 167936; at e 294912; at f 360448
rule7
same a ffs; same d ffs; same e fat; same f ext2
ok a ffs; ok d ffs; ok e fat; ok f ext2
gone

# 2. Refused: a mounted partition, and a place that another partition
# holds; the tables stay as they were.
name=refused
n=$((n + 1))
$SU ./disktool show -v "$vnd" >"$tmp/before.out"
mnt a ffs
if apply 'move a at=70000'; then
	bad "a mounted partition was moved"
elif ! grep -q 'a is mounted' "$tmp/apply.out"; then
	bad "the refusal does not say a is mounted"
	cat "$tmp/apply.out" >&2
fi
$SU umount /mnt
apply 'move d at=131072' && bad "d was moved onto b"
$SU ./disktool show -v "$vnd" >"$tmp/after.out"
tables "$tmp/before.out" >"$tmp/t.before"
tables "$tmp/after.out" >"$tmp/t.after"
cmp -s "$tmp/t.before" "$tmp/t.after" || bad "the tables changed"
gone

# 3. Copies to free space of the same disk: the copy has the data and
# passes fsck, and so does the source.
name=copy
n=$((n + 1))
apply_ok 'copy a to=g' 'copy d to=h' 'copy e to=i' 'copy f to=j'
rule7
for p in a:g:ffs d:h:ffs e:i:fat f:j:ext2; do
	IFS=: read -r s c k <<EOF
$p
EOF
	[ -n "$(off "$c")" ] || { bad "no $c"; continue; }
	same "$c" "$k" "$s"; ok "$c" "$k"; same "$s" "$k"; ok "$s" "$k"
done
gone
detach

# 4. GPT entries with no disklabel: the letters of the kernel follow the
# entries; then with a disklabel, the letter that disktool gave each.
name=gpt-entries
n=$((n + 1))
new 128
apply_ok 'init gpt' 'create gpt0 size=16M type=efi fs=fat16' \
    'create gpt1 size=16M at=40960 type=linux fs=ext2'
put "$(letter MSDOS)" fat; put "$(letter ext2fs)" ext2
cp "$tmp/sum.$(letter MSDOS)" "$tmp/sum.fat"
cp "$tmp/sum.$(letter ext2fs)" "$tmp/sum.ext2"
s1=$(start 1)
apply_ok "move gpt1 at=$((s1 + 300))" 'move gpt0 at=81920'
[ "$(start 0)" = 81920 ] || bad "gpt0 starts at $(start 0), not 81920"
[ "$(start 1)" = $((s1 + 300)) ] || bad "gpt1 did not move by 300"
rule7
same "$(letter MSDOS)" fat fat; ok "$(letter MSDOS)" fat
same "$(letter ext2fs)" ext2 ext2; ok "$(letter ext2fs)" ext2
apply_ok 'copy gpt0 to=gpt2'
rule7
for l in $($SU disklabel "$vnd" | awk '$4 == "MSDOS" { sub(":", "", $1);
    print $1 }'); do
	same "$l" fat fat; ok "$l" fat
done
apply_ok 'create gpt3 size=60M at=131072 type=openbsd' 'create a size=8M' \
    'check gpt0' 'check gpt1'
l=$(letter ext2fs)
apply_ok "move gpt1 at=$s1"
[ "$(start 1)" = "$s1" ] || bad "gpt1 starts at $(start 1), not $s1"
at "$l" "$s1"
rule7
same "$l" ext2 ext2; ok "$l" ext2
gone
detach

# 5. MBR: a FAT entry with a letter moves; then the OpenBSD partition
# moves into the space it left, with a (Phase 14).
name=mbr-entries
n=$((n + 1))
new 128
apply_ok 'init mbr' 'create mbr3 size=64M at=131072 type=openbsd' \
    'create a size=16M' 'create mbr0 size=16M type=msdata fs=fat16'
l=$(letter MSDOS)
[ -n "$l" ] || bad "mbr0 has no letter"
put "$l" fat; put a ffs
s0=$(start 0)
apply_ok 'move mbr0 at=65536'
[ "$(start 0)" = 65536 ] || bad "mbr0 starts at $(start 0), not 65536"
at "$l" 65536
rule7
same "$l" fat; ok "$l" fat; same a ffs; ok a ffs
a0=$(off a)
apply_ok 'move mbr3 at=98304'
[ "$(start 3)" = 98304 ] || bad "mbr3 starts at $(start 3), not 98304"
at a $((a0 - 32768))
rule7
same a ffs; ok a ffs
apply_ok "move mbr0 at=$s0"
at "$l" "$s0"
same "$l" fat; ok "$l" fat
gone
detach

# 6. A copy to another disk: the source on the first vnd, the copy on the
# second, which gets a new GPT in the same queue.
name=copy-disks
n=$((n + 1))
new 64
new 64 disk2 "$vnd2"
apply_ok 'init gpt' 'create gpt0 size=rest type=openbsd' \
    'create a size=16M' 'create d size=16M fs=ext2'
put a ffs; put d ext2
if ! apply_on "$vnd2" 'init gpt' 'create gpt0 size=rest type=openbsd' \
    "copy $vnd:a to=a" "copy $vnd:d to=e"; then
	bad "the copy to $vnd2 fails"
	cat "$tmp/apply.out" >&2
fi
same a ffs a "$vnd2"; ok a ffs "$vnd2"
same e ext2 d "$vnd2"; ok e ext2 "$vnd2"
same a ffs; same d ext2
# The source must be on the disk: a letter it does not have is refused.
apply_on "$vnd2" "copy $vnd:k to=k" && bad "a copy of no partition ran"
detach

# 7. Stops at each kind of point; resume finishes or puts back.
name=resume
n=$((n + 1))
new 128
apply_ok 'init gpt' 'create gpt0 size=rest type=openbsd' \
    'create a size=32M' 'create d size=16M at=80000 fs=ffs1'
a0=$(off a)
put a ffs; put d ffs
stopped 2:w 'move a at=120000'
at a "$a0"
resume finish "$vnd"
at a 120000; same a ffs; ok a ffs; rule7; gone
stopped 5:s "move a at=$a0"
resume back
at a 120000; same a ffs; ok a ffs; rule7; gone
# Buffered: the chunk goes in the journal first.
stopped 3:d 'move d at=80100'
resume finish
at d 80100; same d ffs; ok d ffs; rule7; gone
stopped 4:h 'move d at=80000'
resume back
at d 80100; same d ffs; ok d ffs; gone
stopped 7:b 'move d at=80000'
resume finish
at d 80000; same d ffs; ok d ffs; gone
# The journal says "tables": the data is at the new place, and finish is
# all that resume does.
stopped 0:t 'move d at=85000'
if echo "$vnd" | dt resume back >"$tmp/resume.out" 2>&1; then
	bad "resume back ran in the tables state"
fi
$SU test -s "$J" || bad "resume back took the journal away"
resume finish
at d 85000; same d ffs; ok d ffs; rule7; gone
# A stop while the journal is made: no chunk has moved, and there is no
# journal to resume (it is made under another name, then renamed).
STOP=0:c
apply 'move d at=80000'
STOP=
grep -q 'test: stopped at 0:c' "$tmp/apply.out" ||
    { bad "apply did not stop at 0:c"; cat "$tmp/apply.out" >&2; }
at d 85000; same d ffs; ok d ffs; gone
dt resume >"$tmp/resume.out" 2>&1
grep -q '^No move was stopped' "$tmp/resume.out" ||
    { bad "resume finds a move after a stop at 0:c"; cat "$tmp/resume.out" >&2; }
# The tables are written: finish takes the journal away.
stopped 0:r 'move d at=80000'
at d 80000
resume finish
at d 80000; same d ffs; ok d ffs; rule7; gone
same a ffs; ok a ffs
detach

# 8. The screen moves d to the end of the free space after it, and
# applies the queue: the flusher of write caches runs for the screen too.
name=screen
n=$((n + 1))
new 64
apply_ok 'init gpt' 'create gpt0 size=rest type=openbsd' \
    'create a size=16M' 'create d size=16M at=40000 fs=ffs1'
put d ffs
sock=disktool-move-$$
tk() {
	tmux -L "$sock" send-keys -t dt "$@"
	sleep 1
}
screen() {
	tmux -L "$sock" capture-pane -p -t dt
}
# wait_for TEXT: up to 60 seconds.
wait_for() {
	w=0
	while [ "$w" -lt 60 ] && ! screen | grep -q "$1"; do
		sleep 1
		w=$((w + 1))
	done
	screen | grep -q "$1"
}
tmux -L "$sock" -f /dev/null new-session -d -s dt -x 100 -y 30 \
    "$SU env DISKTOOL_TEST_DISKS=$vnd DISKTOOL_BACKUPS=$tmp/backups \
    DISKTOOL_FSTAB=$tmp/fstab DISKTOOL_JOURNAL=$J TERM=screen \
    ./disktool-test $vnd; echo exit \$?; sleep 600"
sleep 1
tk Down Down Down Down
tk v
tk e n d Enter
tk a
tk y
tk "$vnd" Enter
if wait_for 'Press Enter'; then
	tk Enter
	tk q
	wait_for '^exit 0$' || { bad "the screen does not exit 0"; screen >&2; }
else
	bad "Apply of the screen did not end"
	screen >&2
fi
tmux -L "$sock" kill-server 2>/dev/null
[ "$(off d)" != 40000 ] || bad "d did not move"
same d ffs; ok d ffs; rule7; gone
detach

# 9. A new entry with no filesystem, over the FAT16 of a deleted one that
# is larger than it: it has no filesystem until the queue ends, so the
# move copies its blocks and the resize changes the tables only (Apply
# read the old FAT16 again, and stopped).
name=no-fs
n=$((n + 1))
new 64
apply_ok 'init gpt' 'create gpt0 size=16M type=efi fs=fat16'
s0=$(start 0)
apply_ok 'delete gpt0' "create gpt0 size=8M at=$s0 type=efi fs=none" \
    'move gpt0 at=40960' 'resize gpt0 size=12M'
[ "$(start 0)" = 40960 ] || bad "gpt0 starts at $(start 0), not 40960"
grep -q 'fsck_msdos' "$tmp/apply.out" && bad "a check ran on gpt0"
rule7; gone
detach

if [ "$fail" -ne 0 ]; then
	echo "test_move: $fail checks failed in $n tests" >&2
	exit 1
fi
echo "test_move: $n tests passed${E2:+ (with e2fsprogs)}"
