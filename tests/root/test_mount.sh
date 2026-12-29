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
# test_mount.sh: mount and unmount now, from the screen in tmux(1), on a
# vnd(4) disk, with the test build (Phase 10). An FFS is mounted, then a
# busy unmount (a shell in the folder) shows "Device busy" and leaves it
# mounted, then it is unmounted. An ext2 and a FAT are mounted read-only.
# Swap on a vnd shows the refusal of the kernel. After each, the screen
# shows the disk as it is.
#
# Needs root (doas) and tmux, and changes nothing but a vnd device, /mnt
# and files in its own temporary folder. Run it only in the test VM (plan
# D7), with DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_mount: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
if ! command -v tmux >/dev/null 2>&1; then
	echo "test_mount: no tmux(1): skipped"
	exit 0
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_mount: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_mount: $vnd is in use" >&2
	exit 1
fi
if mount | grep -q ' on /mnt '; then
	echo "test_mount: /mnt is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-mount.XXXXXXXXXX) || exit 1
sock=disktool-mount-$$
cleanup() {
	tmux -L "$sock" kill-server 2>/dev/null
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

# The disk: swap first (FAT would write over the disklabel sector), then
# FFS, ext2 and FAT16. The rows of the screen: disk, GPT 0, b, a, d, e.
dd if=/dev/zero of="$tmp/disk.img" bs=1m count=160 2>/dev/null
$SU vnconfig "$vnd" "$tmp/disk.img" || exit 1
printf '%s\n' "init gpt" "create gpt0 size=rest type=openbsd" \
    "create b size=8M fstype=swap" "create a size=32M fs=ffs2" \
    "create d size=32M fs=ext2" "create e size=40M fs=fat16" >"$tmp/make"
if ! echo "$vnd" | $DT apply "$vnd" "$tmp/make" >"$tmp/apply.out" 2>&1
then
	bad "the disk cannot be made"
	cat "$tmp/apply.out" >&2
	exit 1
fi

pane() { tmux -L "$sock" capture-pane -p -t dt; }
k() { tmux -L "$sock" send-keys -t dt "$@"; sleep 1; }
# shows TEXT: the status line (the line above the keys) says TEXT.
shows() {
	if ! pane | tail -2 | head -1 | grep -q "$1"; then
		bad "the status line does not say \"$1\""
		pane >&2
	fi
}
mounted() {	# mounted DEV OPTIONS: mount(8) shows DEV on /mnt
	if ! mount | grep -q "^/dev/$1 on /mnt type .*$2"; then
		bad "/dev/$1 is not mounted on /mnt ($2)"
		mount >&2
	fi
}
tmux -L "$sock" -f /dev/null new-session -d -s dt -x 100 -y 40 \
    "$DT $vnd; echo exit \$?; sleep 600"
sleep 2

# 1. FFS: mounted read and write; the row shows /mnt.
name=mount-ffs
n=$((n + 1))
k Down Down Down o
k C-u / m n t Enter
shows "mounted /dev/${vnd}a on /mnt"
mounted "${vnd}a" "local"
pane | grep -q '^   a .* /mnt ' || bad "the row of a does not show /mnt"

# 2. Busy: a shell in /mnt; umount says so, and a stays mounted.
name=busy
n=$((n + 1))
$SU sh -c 'cd /mnt && exec sleep 6' &
sleep 1
k o y
shows "Device busy"
mounted "${vnd}a" "local"
wait

# 3. Unmount: a is not mounted after it.
name=unmount
n=$((n + 1))
k o y
shows "unmounted /mnt"
mount | grep -q "^/dev/${vnd}a " && bad "a is still mounted"

# 4. ext2 and FAT, read-only.
name=read-only
n=$((n + 1))
for l in d e; do
	k Down o
	k C-u / m n t Down Right Enter
	shows "mounted /dev/$vnd$l on /mnt, read-only"
	mounted "$vnd$l" "read-only"
	k o y
	shows "unmounted /mnt"
done

# 5. Swap on a vnd: the kernel refuses it, and the screen says why.
name=swap
n=$((n + 1))
k Up Up Up o y
shows "Operation not supported"

k q
pane | grep -q '^exit 0$' || bad "the screen does not exit 0"
if [ "$fail" -ne 0 ]; then
	echo "test_mount: $fail failures in $n tests" >&2
	exit 1
fi
echo "test_mount: $n tests passed"
