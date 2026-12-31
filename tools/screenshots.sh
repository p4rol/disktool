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
# screenshots.sh [DIR]: draws the pictures of the screen for the README in
# DIR (docs/screenshots if not given). It makes two disk images with
# tests/mkimg, makefs(8) and newfs_ext2fs(8), runs disktool -f on them in
# tmux(1) at 80 x 24, sends keys, and draws each screen as an SVG picture
# with tools/screen_svg.awk. The disks are made up: no real disk, no root.
# Run "make disktool tests/mkimg" first. The images need about 700M in
# TMPDIR (/tmp if not set).

top=$(cd "$(dirname "$0")/.." && pwd) || exit 1
out=${1:-$top/docs/screenshots}
for f in disktool tests/mkimg; do
	if [ ! -x "$top/$f" ]; then
		echo "screenshots: no $f: run make disktool tests/mkimg" >&2
		exit 1
	fi
done
for c in tmux makefs newfs_ext2fs; do
	if ! command -v $c >/dev/null 2>&1; then
		echo "screenshots: no $c(8) here" >&2
		exit 1
	fi
done
mkdir -p "$out" || exit 1
out=$(cd "$out" && pwd) || exit 1

tmp=$(mktemp -d "${TMPDIR:-/tmp}/disktool-shots.XXXXXXXXXX") || exit 1
sock=disktool-shots-$$
trap 'tmux -L "$sock" kill-server 2>/dev/null; rm -rf "$tmp"' 0
trap 'exit 1' 1 2 15

mk() {	# mk WHAT CMD...: runs CMD and stops when it fails
	what=$1
	shift
	if ! "$@" >"$tmp/mk.out" 2>&1; then
		echo "screenshots: cannot make $what:" >&2
		cat "$tmp/mk.out" >&2
		exit 1
	fi
}

# The files in the filesystems: zeros, so that Used is not 0.
mkdir -p "$tmp/efi/EFI/BOOT" "$tmp/root/etc" "$tmp/home/user"
mk files dd if=/dev/zero of="$tmp/efi/EFI/BOOT/BOOTX64.EFI" bs=1k \
    count=400
mk files dd if=/dev/zero of="$tmp/root/bsd" bs=1m count=24
mk files dd if=/dev/zero of="$tmp/root/etc/rc" bs=1k count=40
mk files dd if=/dev/zero of="$tmp/home/user/photos.tar" bs=1m count=96
# A fixed volume ID (3232-3232): with none, makefs makes one from the time.
mk efi.fs makefs -T 0 -t msdos \
    -o fat_type=32,volume_id=842150450,volume_label=EFISYS -s 260m \
    "$tmp/efi.fs" "$tmp/efi"
mk linux.fs newfs_ext2fs -q -F -s 1048576 -v linux "$tmp/linux.fs"
mk root.fs makefs -T 0 -t ffs -o version=2 -s 256m "$tmp/root.fs" \
    "$tmp/root"
mk home.fs makefs -T 0 -t ffs -o version=2 -s 384m "$tmp/home.fs" \
    "$tmp/home"

# disk.img, 2G with GPT: EFI, Linux and OpenBSD, and free space at the
# end. The OpenBSD partition has a disklabel with a root, swap and /home,
# and free space.
cat >"$tmp/disk.spec" <<'EOF'
size 4194304
gpt
gptpart 0 efi 2048 532480 EFI
put 2048 efi.fs
gptpart 1 linux 534528 1048576 Linux
put 534528 linux.fs
gptpart 2 openbsd 1583104 2097152 OpenBSD
label 3f6a1c2e9b4d7081 1583104 3680256
part a 1583104 524288 4.2BSD
put 1583104 root.fs
part b 2107392 262144 swap
part d 2369536 786432 4.2BSD
put 2369536 home.fs
EOF
# blank.img, 32G with no table, for the new disk form.
printf 'size 67108864\n' >"$tmp/blank.spec"
for d in disk blank; do
	mk $d.img sh -c "cd '$tmp' && '$top/tests/mkimg' $d.spec $d.img"
done
rm -f "$tmp"/*.fs

# settle: waits until the screen stays the same for 0.2 seconds.
settle() {
	prev=
	i=0
	sleep 0.2
	while [ "$i" -lt 50 ]; do
		cur=$(tmux -L "$sock" capture-pane -p -t dt)
		if [ -n "$cur" ] && [ "$cur" = "$prev" ]; then
			return
		fi
		prev=$cur
		sleep 0.2
		i=$((i + 1))
	done
}

# start IMAGE: runs disktool -f IMAGE in a new window, in the folder of
# the images, so that the screen shows no temporary path.
start() {
	img=$1
	tmux -L "$sock" kill-server 2>/dev/null
	tmux -L "$sock" -f /dev/null new-session -d -s dt -x 80 -y 24 \
	    "cd $tmp && env TERM=screen-256color LC_ALL=en_US.UTF-8 \
	    $top/disktool -f $img; sleep 600"
	tmux -L "$sock" set-option -t dt status off >/dev/null
	settle
}

keys() {
	tmux -L "$sock" send-keys -t dt "$@"
	settle
}

# shot NAME: draws the screen as DIR/NAME.svg.
shot() {
	tmux -L "$sock" capture-pane -e -p -t dt >"$tmp/$1.txt" || exit 1
	if [ ! -s "$tmp/$1.txt" ]; then
		echo "screenshots: $1: an empty screen" >&2
		exit 1
	fi
	awk -v title="disktool -f $img" -v cols=80 -v rows=24 \
	    -f "$top/tools/screen_svg.awk" "$tmp/$1.txt" >"$out/$1.svg" ||
	    exit 1
	echo "screenshots: $out/$1.svg"
}

start disk.img
keys Down Down Down Down
shot overview
keys Up Up Up Enter
shot info
keys q Down Down Down Down Down Down n
keys Down C-u 2 0 0 M Down Down Down / s r v
shot new
keys Enter
keys a
shot steps
keys q q y

start blank.img
keys n b
keys Down Down Down 8 G
shot newdisk
keys Enter
shot newdisk-queued
keys q y
