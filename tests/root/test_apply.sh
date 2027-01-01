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
# test_apply.sh: Apply and restore on vnd(4) disks, with the test build.
# For each queue:
#   1. disktool apply writes it, and says each step;
#   2. fdisk(8) and disklabel(8) read the tables that disktool shows
#      (plan, rule 7), and fsck -n passes on each new filesystem;
#   3. disktool restore (or restore.sh) puts the tables back as they were.
# Also: a partition mounted after the question, or a table changed by
# another program, stops the queue before it writes; the test build
# refuses a disk that is not on its list, and the disk of /; check runs
# fsck_ext2fs again when it stops on SIGSEGV (a fault of fsck_ext2fs), and
# e2fsck in its place when the e2fsprogs package is there; an old
# disklabel under a new OpenBSD entry gets zeros first;
# and Apply from the screen (in tmux(1)) writes too.
#
# Needs root (doas) and changes nothing but vnd devices, /mnt and files in
# its own temporary folder. Run it only in the test VM (plan D7), with
# DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_apply: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
vnd2=${VND2:-vnd1}
for v in "$vnd" "$vnd2"; do
	case $v in
	vnd[0-9]) ;;
	*)	echo "test_apply: $v is not a vnd device" >&2; exit 1 ;;
	esac
	if $SU vnconfig -l 2>/dev/null | grep -q "^$v: covering"; then
		echo "test_apply: $v is in use" >&2
		exit 1
	fi
done

tmp=$(mktemp -d /tmp/disktool-apply.XXXXXXXXXX) || exit 1
cleanup() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd" 2>/dev/null
	$SU vnconfig -u "$vnd2" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

DISKTOOL_KEEP="$tmp/img" sh tests/test_show.sh -k >/dev/null || exit 1
DT="$SU env DISKTOOL_TEST_DISKS=$vnd DISKTOOL_BACKUPS=$tmp/backups \
DISKTOOL_FSTAB=$tmp/fstab ./disktool-test"
printf '%s\n' '# the test fstab' 'abcdef0123456789.a / ffs rw 1 1' \
    >"$tmp/fstab"

fail=0
n=0
bad() {
	echo "FAIL $name: $*" >&2
	fail=$((fail + 1))
}

# dt_label, bsd_label, dt_outer, bsd_outer, tables, rule7.
. tests/root/lib.sh

# attach IMAGE: a copy of IMAGE on the vnd; saves its tables.
attach() {
	cp "$1" "$tmp/disk.img" || exit 1
	$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
	$SU ./disktool show -v "$vnd" >"$tmp/before.out"
}
detach() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd"
}

# apply FILE [CMD]: runs CMD (if any) before it answers the question,
# after disktool has read the disk and the queue.
apply() {
	{ [ $# -gt 1 ] && { sleep 2; eval "$2"; }; echo "$vnd"; } |
	    $DT apply "$vnd" "$1" >"$tmp/apply.out" 2>&1
}

# fs LETTER KIND: disktool shows the filesystem KIND on LETTER.
fs() {
	if ! grep -q "^  $1 .*  $2 " "$tmp/show.out"; then
		bad "$1 does not hold $2"
		grep "^  $1 " "$tmp/show.out" >&2
	fi
}

fsck_ok() {	# fsck_ok PROGRAM LETTER
	if ! $SU "$1" -n "/dev/r$vnd$2" >"$tmp/fsck.out" 2>&1; then
		bad "$1 -n on $2 fails"
		cat "$tmp/fsck.out" >&2
	fi
}

# restored: the tables are those of before.out again.
restored() {
	$SU ./disktool show -v "$vnd" >"$tmp/after.out"
	tables "$tmp/before.out" >"$tmp/t.before"
	tables "$tmp/after.out" >"$tmp/t.after"
	if ! cmp -s "$tmp/t.before" "$tmp/t.after"; then
		bad "restore did not put the tables back ($1)"
		diff -u "$tmp/t.before" "$tmp/t.after" >&2
	fi
}

last_backup() {
	$SU sh -c "ls -td $tmp/backups/*/" | head -1 | sed 's,/$,,'
}

# 1. A new GPT disk with every filesystem, then restore.sh.
name=new-gpt
n=$((n + 1))
dd if=/dev/zero of="$tmp/blank.img" bs=1m count=128 2>/dev/null
attach "$tmp/blank.img"
cat >"$tmp/q1" <<EOF
init gpt
create gpt0 size=8M type=efi fs=fat16 label=EFISYS
create gpt1 size=rest type=openbsd
create a size=16M mount=/test
create b size=8M fstype=swap
create d size=8M fs=ext2 label=data
create e size=8M fs=ffs1
check a
check d
check gpt0
EOF
if ! apply "$tmp/q1"; then
	bad "apply exits non-zero"
	cat "$tmp/apply.out" >&2
fi
rule7
fs a ffs2; fs d ext2; fs e ffs1
grep -q '^  0 .*  fat16 ' "$tmp/show.out" || bad "GPT 0 does not hold fat16"
fsck_ok fsck_ffs a; fsck_ok fsck_ffs e; fsck_ok fsck_ext2fs d
duid=$(sed -n 's/^  duid //p' "$tmp/show.out")
grep -q "^$duid.a /test ffs rw 1 2\$" "$tmp/fstab" ||
    bad "fstab has no line for a"
grep -q '^abcdef0123456789.a / ffs rw 1 1$' "$tmp/fstab" ||
    bad "fstab lost its first line"
$SU test -f "$(last_backup)/fstab" || bad "no copy of fstab in the backup"
b=$(last_backup)
if ! $SU sh "$b/restore.sh" "$vnd" >"$tmp/restore.out" 2>&1; then
	bad "restore.sh fails"
	cat "$tmp/restore.out" >&2
fi
# restore.sh cannot make the kernel read the tables: attach again.
$SU vnconfig -u "$vnd" && $SU vnconfig "$vnd" "$tmp/disk.img"
restored restore.sh
detach

# 2. An MBR disk with a label: delete, create, format, mount, check.
name=mbr-label
n=$((n + 1))
attach "$tmp/img/mbr-basic.img"
cat >"$tmp/q2" <<EOF
delete d
create d size=16M
format e fs=ext2 label=again
mount d path=/srv
check d repair=yes
delete b
EOF
if ! apply "$tmp/q2"; then
	bad "apply exits non-zero"
	cat "$tmp/apply.out" >&2
fi
rule7
fs d ffs2; fs e ext2
grep -q '^  b ' "$tmp/show.out" && bad "b is still there"
fsck_ok fsck_ffs d; fsck_ok fsck_ext2fs e
grep -q "^1111111111111111.d /srv ffs rw 1 2\$" "$tmp/fstab" ||
    bad "fstab has no line for d"
echo "$vnd" | $DT restore "$(last_backup)" >"$tmp/restore.out" 2>&1 ||
    { bad "disktool restore fails"; cat "$tmp/restore.out" >&2; }
grep -q '^   read back: the tables are as written$' "$tmp/restore.out" ||
    bad "restore has no read back line"
restored "disktool restore"
detach

# 3. MBR entries: a new MBR, a FAT entry, flags and a type.
name=mbr-entries
n=$((n + 1))
dd if=/dev/zero of="$tmp/blank64.img" bs=1m count=64 2>/dev/null
attach "$tmp/blank64.img"
cat >"$tmp/q3" <<EOF
init mbr
create mbr0 size=16M type=msdata fs=fat16
create mbr1 size=rest type=openbsd active=yes
create a size=8M
flags mbr0 active=yes
type mbr0 type=0e
check mbr0
EOF
if ! apply "$tmp/q3"; then
	bad "apply exits non-zero"
	cat "$tmp/apply.out" >&2
fi
rule7
fs a ffs2
grep -q '^  0\* .*  fat16 ' "$tmp/show.out" ||
    bad "MBR 0 is not active with fat16"
$SU fdisk "$vnd" | grep -q '^\*0: 0E ' || bad "fdisk does not show 0E active"
echo "$vnd" | $DT restore "$(last_backup)" >"$tmp/restore.out" 2>&1 ||
    { bad "disktool restore fails"; cat "$tmp/restore.out" >&2; }
restored "disktool restore"
detach

# 4. Mounted after the question: Apply reads the disk again and stops.
name=in-use
n=$((n + 1))
attach "$tmp/img/mbr-basic.img"
$SU disklabel "$vnd" >"$tmp/label.before" 2>/dev/null
echo "delete d" >"$tmp/q4"
if apply "$tmp/q4" "$SU mount -r /dev/${vnd}d /mnt"; then
	bad "apply goes on with d mounted"
fi
grep -q 'd is mounted: stop' "$tmp/apply.out" ||
    { bad "no word of the mount"; cat "$tmp/apply.out" >&2; }
$SU umount /mnt
$SU disklabel "$vnd" 2>/dev/null | cmp -s - "$tmp/label.before" ||
    bad "the label changed"
detach

# 5. Changed by another program after the question: Apply stops.
name=changed
n=$((n + 1))
attach "$tmp/img/mbr-basic.img"
echo "create f size=8M fs=none" >"$tmp/q5"
if apply "$tmp/q5" "printf 'd e\nw\nq\n' | $SU disklabel -E $vnd \
    >/dev/null 2>&1"; then
	bad "apply goes on after the change"
fi
grep -q 'not as the queue expects (partition e is gone)' "$tmp/apply.out" ||
    { bad "no word of the change"; cat "$tmp/apply.out" >&2; }
$SU disklabel "$vnd" 2>/dev/null | grep -q '^  f:' && bad "f was written"
detach

# 6. The test build: only the disks of its list, never the disk of /.
name=safety
n=$((n + 1))
attach "$tmp/img/mbr-basic.img"
$SU vnconfig "$vnd2" "$tmp/img/gpt-efi.img" || exit 1
echo "create d size=1M fs=none" >"$tmp/q6"
echo "$vnd2" | $DT apply "$vnd2" "$tmp/q6" >"$tmp/apply.out" 2>&1 &&
    bad "apply writes to $vnd2, which is not on the list"
grep -q 'writes only to the disks in DISKTOOL_TEST_DISKS' "$tmp/apply.out" ||
    { bad "no refusal for $vnd2"; cat "$tmp/apply.out" >&2; }
$SU vnconfig -u "$vnd2"
rootdev=$(df -P / | awk 'NR == 2 { print $1 }')
case $rootdev in
/dev/*)	rootdisk=${rootdev#/dev/}; rootdisk=${rootdisk%?} ;;
*)	rootdisk=$(sysctl -n hw.disknames | tr , '\n' |
	    awk -F: -v d="${rootdev%.*}" '$2 == d { print $1 }') ;;
esac
cp "$tmp/fstab" "$tmp/fstab.safety"
echo "mount a path=/" >"$tmp/q7"
echo "$rootdisk" | $SU env DISKTOOL_TEST_DISKS="$rootdisk" \
    DISKTOOL_BACKUPS="$tmp/backups" DISKTOOL_FSTAB="$tmp/fstab" \
    ./disktool-test apply "$rootdisk" "$tmp/q7" >"$tmp/apply.out" 2>&1 &&
    bad "apply goes on with $rootdisk, the disk of /"
grep -q 'holds the root filesystem' "$tmp/apply.out" ||
    { bad "no refusal for $rootdisk"; cat "$tmp/apply.out" >&2; }
cmp -s "$tmp/fstab" "$tmp/fstab.safety" || bad "the fstab changed"
detach

# 8. An old FFS2 superblock (at 64K) where ext2 now goes: Apply clears
# the start of the partition first, or the new ext2 is not found.
name=old-superblock
n=$((n + 1))
attach "$tmp/img/mbr-basic.img"
printf '%s\n' 'format d fs=ffs2' 'delete d' 'create d size=1M at=196672 fs=ext2' \
    >"$tmp/q8"
if ! apply "$tmp/q8"; then
	bad "apply exits non-zero"
	cat "$tmp/apply.out" >&2
fi
rule7
fs d ext2
fsck_ok fsck_ext2fs d
grep -q 'cleared sectors 196672 to 197695' "$tmp/apply.out" ||
    bad "no word of the cleared sectors"
detach

# 9. fsck_ext2fs -f reads one byte past its block map on an 8M ext2, and
# stops on SIGSEGV in about 1 run of 15; check runs it again. 40 checks.
# Then a 64M ext2, where it stops each time: Apply says why. With
# DISKTOOL_E2FSPROGS=none, so that check uses fsck_ext2fs.
name=ext2-check-again
n=$((n + 1))
dt_e2fsck=$DT
DT="$SU env DISKTOOL_E2FSPROGS=none ${DT#"$SU env "}"
attach "$tmp/img/mbr-basic.img"
printf '%s\n' 'delete d' 'create d size=8M at=196672 fs=ext2' >"$tmp/q9"
if ! apply "$tmp/q9"; then
	bad "apply exits non-zero"
	cat "$tmp/apply.out" >&2
fi
fs d ext2
echo 'check d' >"$tmp/q9c"
i=0
while [ "$i" -lt 40 ]; do
	i=$((i + 1))
	if ! apply "$tmp/q9c"; then
		bad "check $i of 40 exits non-zero"
		tail -5 "$tmp/apply.out" >&2
		break
	fi
	grep -q 'again (2 of 5)' "$tmp/apply.out" &&
	    echo "test_apply: check $i of 40: fsck_ext2fs ran again"
done
printf '%s\n' 'delete d' 'create d size=64M at=327744 fs=ext2' 'check d' \
    >"$tmp/q9b"
if apply "$tmp/q9b"; then
	bad "check of a 64M ext2 passes: is fsck_ext2fs fixed?"
fi
fs d ext2
grep -q 'stops on signal 11 each time: it reads past its block map' \
    "$tmp/apply.out" || { bad "no word of the fsck_ext2fs fault"
	tail -5 "$tmp/apply.out" >&2; }
grep -q '2 of 3 operations are done' "$tmp/apply.out" ||
    bad "no word of the operations that are done"
detach
DT=$dt_e2fsck

# 10. With e2fsck (e2fsprogs package), check uses it, on the block device:
# the 64M ext2 passes; with its block bitmap cleared, check fails, and
# check repair=yes repairs it.
name=e2fsck
if [ -x /usr/local/sbin/e2fsck ]; then
	n=$((n + 1))
	attach "$tmp/img/mbr-basic.img"
	printf '%s\n' 'delete d' 'create d size=64M at=327744 fs=ext2' \
	    'check d' >"$tmp/q10"
	if ! apply "$tmp/q10"; then
		bad "check of a 64M ext2 with e2fsck fails"
		tail -5 "$tmp/apply.out" >&2
	fi
	grep -q "^   \$ e2fsck -f -n /dev/${vnd}d\$" "$tmp/apply.out" ||
	    bad "check does not run e2fsck on the block device"
	$SU ./disktool apply -n "$vnd" "$tmp/q10" 2>&1 |
	    grep -q "^   e2fsck -f -n /dev/${vnd}d\$" ||
	    bad "apply -n does not show e2fsck"
	bb=$($SU dumpe2fs "/dev/${vnd}d" 2>/dev/null | awk '/^Group 0:/ { g = 1 }
	    g && /Block bitmap at/ { sub(/.*Block bitmap at /, ""); print $1 + 0
	    exit }')
	$SU dd if=/dev/zero of="/dev/r${vnd}d" bs=1024 seek="${bb:-3}" count=1 \
	    conv=notrunc 2>/dev/null
	echo 'check d' >"$tmp/q10c"
	if apply "$tmp/q10c"; then
		bad "check passes with the block bitmap cleared"
	fi
	grep -q 'e2fsck exits 4' "$tmp/apply.out" ||
	    { bad "no word of e2fsck exit 4"; tail -3 "$tmp/apply.out" >&2; }
	echo 'check d repair=yes' >"$tmp/q10r"
	if ! apply "$tmp/q10r"; then
		bad "check repair=yes fails"
		tail -5 "$tmp/apply.out" >&2
	fi
	grep -q 'e2fsck repaired the filesystem' "$tmp/apply.out" ||
	    bad "no word of the repair"
	apply "$tmp/q10c" || bad "check fails after the repair"
	$SU /usr/local/sbin/e2fsck -f -n "/dev/${vnd}d" >/dev/null 2>&1 ||
	    bad "e2fsck -f -n fails after the repair"
	# A filesystem that is not clean (s_state 0, at byte 58 of the
	# superblock in sector 2) is what a check is for: check repair=yes
	# runs e2fsck, and does not stop at the superblock.
	$SU dd if="/dev/r${vnd}d" bs=512 skip=2 count=1 2>/dev/null >"$tmp/sb"
	printf '\000\000' | dd of="$tmp/sb" bs=1 seek=58 conv=notrunc \
	    2>/dev/null || bad "the superblock copy cannot be changed"
	$SU dd if="$tmp/sb" of="/dev/r${vnd}d" bs=512 seek=2 count=1 \
	    conv=notrunc 2>/dev/null
	$SU ./disktool show "$vnd" | grep -q '^  d .*not clean' ||
	    bad "show does not say that d is not clean"
	if ! apply "$tmp/q10r"; then
		bad "check repair=yes stops on an ext2 that is not clean"
		tail -5 "$tmp/apply.out" >&2
	fi
	$SU dumpe2fs -h "/dev/${vnd}d" 2>/dev/null |
	    grep -q '^Filesystem state: *clean$' ||
	    bad "d is not clean after check repair=yes"
	detach
else
	echo "test_apply: no e2fsck: check with e2fsck is not tested"
fi

# 7. The screen: format and mount d, then y in the steps box, on a disk.
# The screen has its own pledge and unveil, so it gets its own run.
name=screen
if command -v tmux >/dev/null 2>&1; then
	n=$((n + 1))
	attach "$tmp/img/mbr-basic.img"
	sock=disktool-apply-$$
	pane() { tmux -L "$sock" capture-pane -p -t dt -S -100; }
	k() { tmux -L "$sock" send-keys -t dt "$@"; sleep 1; }
	tmux -L "$sock" -f /dev/null new-session -d -s dt -x 100 -y 50 \
	    "$DT $vnd; echo exit \$?; sleep 600"
	sleep 2
	k Down Down Down Down f
	k Enter
	k m
	k / s r v Enter
	k a y
	k "$vnd" Enter
	sleep 3
	pane >"$tmp/screen.out"
	grep -q '\$ newfs ' "$tmp/screen.out" || bad "no newfs on the screen"
	grep -q 'fstab: 1111111111111111.d /srv ffs rw 1 2' "$tmp/screen.out" ||
	    bad "no fstab step on the screen"
	k Enter
	pane | grep -q 'applied; backup: ' || bad "the screen says no backup"
	pane >>"$tmp/screen.out"
	k q
	pane | grep -q '^exit 0$' || bad "the screen does not exit 0"
	tmux -L "$sock" kill-server 2>/dev/null
	[ "$fail" -eq 0 ] || cat "$tmp/screen.out" >&2
	grep -q "^1111111111111111.d /srv ffs rw 1 2\$" "$tmp/fstab" ||
	    bad "fstab has no line for d"
	fsck_ok fsck_ffs d
	echo "$vnd" | $DT restore "$(last_backup)" >"$tmp/restore.out" \
	    2>&1 || { bad "disktool restore fails"; cat "$tmp/restore.out" >&2; }
	restored "disktool restore"
	detach
else
	echo "test_apply: no tmux(1): the screen is not tested"
fi

# 11. ext2 in a GPT entry whose letter has another fstype (MSDOS, as the
# kernel gives the EFI type): newfs_ext2fs refuses it without -I.
name=ext2-any-fstype
n=$((n + 1))
attach "$tmp/img/gpt-efi.img"
echo 'format gpt0 fs=ext2' >"$tmp/q11"
if ! apply "$tmp/q11"; then
	bad "apply exits non-zero"
	cat "$tmp/apply.out" >&2
fi
grep -q "^   \$ newfs_ext2fs -I /dev/r${vnd}i\$" "$tmp/apply.out" ||
    bad "newfs_ext2fs does not get -I"
rule7
fs i ext2
detach

# 12. newfs cannot make an FFS2 of 3136 sectors (the last cylinder group
# has no room for its inodes): Apply refuses it before the first write,
# with a size that works, and that size goes.
name=newfs-size
n=$((n + 1))
attach "$tmp/img/mbr-basic.img"
printf '%s\n' 'create o size=1568K fs=ffs2' >"$tmp/q12"
nb=$($SU sh -c "ls $tmp/backups 2>/dev/null" | wc -l)
if apply "$tmp/q12"; then
	bad "apply of an FFS2 of 1568K exits 0"
fi
grep -q 'newfs cannot make ffs2 in 1.5M (3136 sectors): .*; 1.0M (2048 sectors) works$' \
    "$tmp/apply.out" || { bad "no refusal with a size that works"
	cat "$tmp/apply.out" >&2; }
grep -q '^   \$ newfs' "$tmp/apply.out" && bad "newfs ran"
na=$($SU sh -c "ls $tmp/backups 2>/dev/null" | wc -l)
[ "$na" -eq "$nb" ] || bad "Apply made a backup: it wrote"
restored "refusal"
printf '%s\n' 'create o size=1M fs=ffs2' >"$tmp/q12"
if ! apply "$tmp/q12"; then
	bad "apply of an FFS2 of 1M exits non-zero"
	cat "$tmp/apply.out" >&2
fi
rule7
fs o ffs2
detach

# 13. init none (D27) on a disk: a GPT with no entries, then an MBR with
# no entries, become zeros; the kernel sees no table; restore puts each
# table back.
for t in gpt mbr; do
	name=init-none-$t
	n=$((n + 1))
	if [ "$t" = gpt ]; then
		attach "$tmp/img/gpt-empty.img"
	else
		dd if=/dev/zero of="$tmp/blank32.img" bs=1m count=32 2>/dev/null
		attach "$tmp/blank32.img"
		echo 'init mbr' >"$tmp/q13"
		apply "$tmp/q13" || { bad "init mbr fails"; cat "$tmp/apply.out" >&2; }
		$SU ./disktool show -v "$vnd" >"$tmp/before.out"
	fi
	echo 'init none' >"$tmp/q13"
	if ! apply "$tmp/q13"; then
		bad "apply exits non-zero"
		cat "$tmp/apply.out" >&2
	fi
	grep -q 'read back: the tables are as written' "$tmp/apply.out" ||
	    bad "no read back line"
	$SU ./disktool show -v "$vnd" >"$tmp/show.out"
	head -1 "$tmp/show.out" | grep -q ', no table$' ||
	    { bad "the disk still has a table"; head -3 "$tmp/show.out" >&2; }
	left=$(tr -d '\000' <"$tmp/disk.img" | wc -c | tr -d ' ')
	[ "$left" -eq 0 ] || bad "the image has $left bytes that are not zero"
	echo "$vnd" | $DT restore "$(last_backup)" >"$tmp/restore.out" 2>&1 ||
	    { bad "disktool restore fails"; cat "$tmp/restore.out" >&2; }
	restored "init none of a $t"
	detach
done

# 14. A new OpenBSD entry and an FFS2 on a disk whose MBR was wiped, with
# an old disklabel still in sector 2049: zeros go over it before the
# entry is written, so the kernel does not show it, and newfs runs.
# restore puts the old sector back.
name=old-label
n=$((n + 1))
attach "$tmp/img/old-label.img"
printf '%s\n' 'init mbr' 'create mbr3 size=rest type=openbsd' \
    'create a size=rest fs=ffs2' >"$tmp/q14"
if ! apply "$tmp/q14"; then
	bad "apply exits non-zero"
	cat "$tmp/apply.out" >&2
fi
grep -q 'wrote zeros over an old disklabel in sector 2049' "$tmp/apply.out" ||
    bad "no zeros over the old disklabel"
$SU ./disktool show -v "$vnd" >"$tmp/show.out"
grep -q '^  duid 7777777777777777$' "$tmp/show.out" &&
    bad "the old disklabel is back"
fs a ffs2
fsck_ok fsck_ffs a
rule7
echo "$vnd" | $DT restore "$(last_backup)" >"$tmp/restore.out" 2>&1 ||
    { bad "disktool restore fails"; cat "$tmp/restore.out" >&2; }
restored "a new OpenBSD entry over an old disklabel"
sect() { dd if="$1" bs=512 skip=2049 count=1 2>/dev/null | sha256 -q; }
[ "$(sect "$tmp/disk.img")" = "$(sect "$tmp/img/old-label.img")" ] ||
    bad "restore did not put back the old disklabel sector"
detach

if [ "$fail" -ne 0 ]; then
	echo "test_apply: $fail failures in $n tests" >&2
	exit 1
fi
echo "test_apply: $n tests passed"
