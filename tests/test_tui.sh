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
# test_tui.sh [-g]: runs the screen in tmux(1) on the test images, sends
# keys, and compares each screen with tests/golden/tui-NAME.txt. The
# captures are text only: line drawing shows as the VT100 letters (q, x)
# when the terminal is vt220. The colour runs use TERM=screen-256color, the
# terminal that tmux is, so that keys such as End arrive as curses knows
# them; vt220 has no End key, so its run uses the arrow keys only. With -g
# it writes the golden files instead; check them with git diff. No root, no
# disk. The queue run saves its queue in the folder of the images.
set -u
cd "$(dirname "$0")/.." || exit 1
top=$(pwd)
gold=0
[ "${1:-}" = -g ] && gold=1
if ! command -v tmux >/dev/null 2>&1; then
	echo "test_tui: no tmux(1): skipped"
	exit 0
fi

tmp=$(mktemp -d /tmp/disktool-tui.XXXXXXXXXX) || exit 1
sock=disktool-tui-$$
trap 'tmux -L "$sock" kill-server 2>/dev/null; rm -rf "$tmp"' 0
trap 'exit 1' 1 2 15
unset TMUX
DISKTOOL_KEEP="$tmp/img" sh tests/test_show.sh -k || exit 1
I=$tmp/img

fail=0
n=0
[ "$gold" -eq 1 ] && mkdir -p tests/golden
# The form of a new DUID offers this one, not a random one.
DISKTOOL_NEWDUID=0123456789abcdef
export DISKTOOL_NEWDUID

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

# start COLS LINES TERM LOCALE ARGS...: runs disktool ARGS in a new window,
# in the folder of the images, so that the screens show no temporary path.
start() {
	w=$1 h=$2 t=$3 l=$4
	shift 4
	tmux -L "$sock" kill-server 2>/dev/null
	tmux -L "$sock" -f /dev/null new-session -d -s dt -x "$w" -y "$h" \
	    "cd $I && env TERM=$t LC_ALL=$l $top/disktool $*; echo exit \$?;
	    sleep 600"
	tmux -L "$sock" set-option -t dt status off >/dev/null
	settle
}

keys() {
	tmux -L "$sock" send-keys -t dt "$@"
	settle
}

resize() {
	tmux -L "$sock" resize-window -t dt -x "$1" -y "$2"
	settle
}

# check NAME: compares the screen with tests/golden/tui-NAME.txt. The
# folder of the images shows as IMG, and the time of a backup as STAMP.
check() {
	n=$((n + 1))
	tmux -L "$sock" capture-pane -p -t dt | sed -e 's/ *$//' \
	    -e "s|$I|IMG|g" -e 's/[0-9]\{8\}T[0-9]\{6\}Z/STAMP/g' \
	    >"$tmp/tui-$1.txt"
	# An empty capture: tmux did not start; never a golden file.
	if ! [ -s "$tmp/tui-$1.txt" ]; then
		echo "FAIL tui-$1: no screen" >&2
		fail=$((fail + 1))
	elif [ "$gold" -eq 1 ]; then
		cp "$tmp/tui-$1.txt" "tests/golden/tui-$1.txt"
	elif ! cmp -s "$tmp/tui-$1.txt" "tests/golden/tui-$1.txt"; then
		echo "FAIL tui-$1:" >&2
		diff -u "tests/golden/tui-$1.txt" "$tmp/tui-$1.txt" >&2
		fail=$((fail + 1))
	fi
}

# 1. A GPT disk in colour: rows, info, help, and a clean exit.
start 80 24 screen-256color en_US.UTF-8 -f "gpt-efi.img"
check gpt-efi
keys Down Down Down
check gpt-efi-i
keys Enter
check gpt-efi-info
keys q '?'
check help
keys End
check help-end
keys q q
check quit

# 2. vt220 with no colours: three disks, notes, the disk info.
start 80 24 vt220 C -f "overlaps.img" -f "whole-disk-c.img" \
    -f "hybrid.img"
check vt220-overlaps
keys Down Down Down Down
check vt220-overlaps-a
keys Tab Down Down Down Down Down Down
check vt220-whole-disk-c
keys Tab Enter
check vt220-hybrid-info
keys q Left
check vt220-back

# 3. More rows than the table has lines.
start 80 24 screen-256color en_US.UTF-8 -f "gpt-many.img"
check scroll-top
keys End
check scroll-end
keys PPage
check scroll-pgup

# 4. The terminal changes size.
start 80 24 screen-256color en_US.UTF-8 -f "mbr-logical.img"
resize 60 20
check small
resize 120 30
check wide

# 5. The queue: a refusal, the new form and its checks, the preview, delete
# and undo, the disk now, the steps, w, and quit with a queue.
start 80 24 screen-256color en_US.UTF-8 -f "gpt-efi.img"
keys Down Down Down Down Down Down d
check queue-refuse-c
keys Up n
check queue-form
keys Down C-u 1 0 0 M Down Down Right Right Down / s r v Enter
check queue-form-error
keys Up Left Left Enter
check queue-new
keys Up d
check queue-delete
keys u
check queue-undo
keys p
check queue-now
keys n
check queue-now-refused
keys p a
check queue-steps
keys q w
check queue-save-form
keys Enter
check queue-saved
n=$((n + 1))
ver=$(sed -n 's/^#define DT_VERSION[^"]*"\(.*\)"/\1/p' src/disktool.h)
if ! printf '%s\n' "# The queue of gpt-efi.img, saved by disktool $ver." \
    "create b size=100M at=149504 fs=ffs2 mount=/srv" |
    cmp -s - "$I/disktool-gpt-efi.img.ops"; then
	echo "FAIL queue-file:" >&2
	cat "$I/disktool-gpt-efi.img.ops" >&2
	fail=$((fail + 1))
fi
keys q
check queue-quit-ask
keys n
check queue-quit-no
keys q y
check queue-quit-yes

# 6. A blank disk: n asks first what the disk is for, with no default
# (enter and other keys do nothing). Data fills the form with one FFS
# partition, no EFI partition and no installboot. Esc cancels the
# question; boot opens the form of a boot disk. The EFI partition of
# 260M does not fit in 32M; with none, installboot on a GPT has no EFI
# partition, and nothing goes in the queue; with no installboot, the
# table, the OpenBSD partition and the automatic layout do. An fstab
# file outside /tmp is refused in the form: the check of Apply cannot see
# the current folder under the unveil of the screen (gate G3).
start 80 24 screen-256color en_US.UTF-8 -f "blank.img"
keys n Enter y
check blank-ask
keys d
check blank-data-form
keys Enter
check blank-data-queued
# A data disk with an MBR: the OpenBSD entry is not active (no *); a
# boot disk with an MBR: it is, as installboot needs.
start 80 24 screen-256color en_US.UTF-8 -f "blank.img"
keys n d Right Enter
check blank-data-mbr
start 80 24 screen-256color en_US.UTF-8 -f "blank.img"
keys n b Right Down C-u n o n e Enter
check blank-boot-mbr
start 80 24 screen-256color en_US.UTF-8 -f "blank.img"
keys n Escape n b
check blank-form
keys Down Down Down Down / r o o t / f Enter
check blank-fstab-error
keys C-u Up Up Up Up
keys Enter
check blank-efi-error
keys Down C-u n o n e Enter
check blank-boot-error
keys Up Up Left Enter
check blank-new-gpt

# 7. Apply on a copy of the blank disk: the steps, a wrong name, then the
# right one; the steps run out of the screen, and the queue is empty after.
cp "$I/blank.img" "$I/apply.img"
start 80 24 screen-256color en_US.UTF-8 -f "apply.img"
keys n b Down C-u n o n e Down Right Right Down Down Down Down Left Enter a
check apply-steps
keys y
check apply-form
keys s d 1 Enter
check apply-wrong
keys C-u a p p l y . i m g Enter
n=$((n + 1))
if ! tmux -L "$sock" capture-pane -p -t dt | grep -q 'Press Enter'; then
	echo "FAIL apply-run:" >&2
	tmux -L "$sock" capture-pane -p -t dt >&2
	fail=$((fail + 1))
fi
keys Enter
check apply-done
keys q
n=$((n + 1))
if ! tmux -L "$sock" capture-pane -p -t dt | grep -q '^exit 0$' ||
    ! ./disktool show -f "$I/apply.img" >"$tmp/apply.out" 2>&1 ||
    ! grep -q 'GPT' "$tmp/apply.out" ||
    ! [ -x "$I/apply.img.disktool/apply.img."*/restore.sh ]; then
	echo "FAIL apply-disk:" >&2
	cat "$tmp/apply.out" >&2
	ls -lR "$I/apply.img.disktool" >&2
	fail=$((fail + 1))
fi

# 8. Resize: the form of a partition, then on the disk row the new space
# of a disk that has grown, and its steps.
start 80 24 screen-256color en_US.UTF-8 -f "gpt-grown.img"
keys Down Down r
check resize-form
keys C-u 6 4 M Enter
check resize-queued
keys u Home r
check grow-ask
keys y
check grow-queued
keys a
check grow-steps
keys q q y

# 9. Move and copy: the move form, a move by a size from where it is, the
# copy form, a copy to the other disk (whose queue the screen then shows),
# and its steps. With the other disk, the form offers the first free
# letter of that disk (b, not f) and shows it before it queues (gate G3).
start 80 24 screen-256color en_US.UTF-8 -f "mbr-basic.img" -f "gpt-efi.img"
keys Down Down Down Down Down v
check move-form
keys Escape
keys y
check copy-form
keys Right Enter
check copy-other-disk
keys Enter
check copy-queued
keys a
check copy-steps
keys Escape
keys BTab v + 1 0 0 M Enter
check move-queued
keys y Right Enter
keys Enter
check copy-refused
keys Escape
keys q q y

# 10. softraid: s on a chunk with metadata opens the attach form, with the
# other chunk of its volume; s on a RAID partition with no metadata opens
# the form of a new volume, which refuses a chunk named twice; metadata of
# another version gives the form of a new volume too; s on c is refused;
# and the steps.
start 80 24 screen-256color en_US.UTF-8 -f "softraid.img"
keys Down Down s
check softraid-attach-form
keys Enter
check softraid-attach-queued
keys Down Down s
check softraid-form
keys Down e Enter
check softraid-refused
keys Escape Down s
check softraid-old-form
keys Escape End s
check softraid-refuse-c
keys a
check softraid-steps
keys Escape q q y

# 11. ctrl-r reads the disks again (Phase 10). Under the screen, disktool
# apply makes a partition: with an empty queue, the screen shows it. Then
# the queue deletes a and makes a partition in the free space after d;
# disktool apply makes e there first, so the second operation no longer
# fits: the screen asks, n keeps all as it was, y takes it out. An image
# that is gone keeps its tab, and Apply refuses its queue.
cp "$I/gpt-efi.img" "$I/refresh.img"
cp "$I/mbr-basic.img" "$I/gone.img"
printf '%s\n' "create d size=50M at=149504 fs=none" >"$tmp/d.ops"
printf '%s\n' "create e size=100M at=251904 fs=none" >"$tmp/e.ops"
start 80 24 screen-256color en_US.UTF-8 -f "refresh.img" -f "gone.img"
under() {
	n=$((n + 1))
	if ! echo refresh.img | ./disktool apply -f "$I/refresh.img" "$1" \
	    >"$tmp/under.out" 2>&1; then
		echo "FAIL refresh-apply $1:" >&2
		cat "$tmp/under.out" >&2
		fail=$((fail + 1))
	fi
}
under "$tmp/d.ops"
keys C-r
check refresh-read
keys Down Down Down Down d Down Down n Enter
check refresh-queue
under "$tmp/e.ops"
keys C-r
check refresh-ask
keys n
check refresh-no
keys C-r y
check refresh-dropped
keys Tab Down Down Down Down Down d
rm -f "$I/gone.img"
keys C-r
check refresh-gone
keys a
check refresh-gone-apply
keys Down
check refresh-gone-status
keys q y

# 12. Relabel (Phase 10): e on the FAT32 of GPT 0 opens the form with the
# label now; the preview shows the new one, in the info box too. e on FFS
# is refused.
start 80 24 screen-256color en_US.UTF-8 -f "gpt-efi.img"
keys Down e
check relabel-form
keys C-u D A T A Enter
check relabel-queued
keys Down Down Down e
check relabel-refused
keys Up Up Up Enter
check relabel-info
keys q q y

# 13. A new DUID (Phase 10): t on the disk row opens the form with a new
# DUID; the header of the preview shows it, and a bad one is refused.
start 80 24 screen-256color en_US.UTF-8 -f "gpt-efi.img"
keys t
check duid-form
keys C-u 1 2 3 Enter
check duid-refused
keys C-u 0 a 1 b 2 c 3 d 4 e 5 f 6 0 7 1 Enter
check duid-queued
keys q y

# 14. Mount and unmount now (Phase 10): o on an image is refused; with a
# queue, o asks for Apply or undo first.
start 80 24 screen-256color en_US.UTF-8 -f "gpt-efi.img"
keys Down Down Down Down o
check now-image
keys d o
check now-queue
keys q y

# 15. Delete a table (Phase 11, D27): d on the disk row of a GPT with no
# entries asks, then queues init none. On a disk with no table, and on an
# MBR with a disklabel, d says why not.
start 80 24 screen-256color en_US.UTF-8 -f "gpt-empty.img" \
    -f "mbr-empty-label.img"
keys d
check none-ask
keys y
check none-queued
keys d
check none-no-table
keys Tab d
check none-refused
keys q y

# 16. The start of a new ext2 (Phase 11): the form leaves the start empty,
# and the queue puts the letter after the disklabel, which is in the
# first sector of the free space.
start 80 24 screen-256color en_US.UTF-8 -f "mbr-label-empty.img"
keys Down Down n
check start-form
keys Down Down Down Right Right Right Right Right Enter
check start-queued
keys q y

# 17. A new volume ID (Phase 12): the e form has a field for it; with the
# label as it is, only the uuid line goes in the queue, and the info box
# of the row says that a new one is queued.
start 80 24 screen-256color en_US.UTF-8 -f "gpt-efi.img"
keys Down e
check uuid-form
keys Down Right Enter
check uuid-queued
keys Enter
check uuid-info
keys q q y

# 18. Find (Phase 13): L asks where, then lists the finds. Enter on one
# queues recover, and the list says so; the preview shows the letter. On
# the GPT of lost-gpt, enter asks first: init gpt replaces the table.
start 80 24 screen-256color en_US.UTF-8 -f "lost-letter.img"
keys L
check find-where
keys f
check find-list
keys Down Enter
check find-queued
keys Escape
check find-preview
keys q y
start 80 24 screen-256color en_US.UTF-8 -f "lost-gpt.img"
keys L w
check find-gpt
keys Enter
check find-gpt-ask
keys y
check find-gpt-queued
keys Escape q y

# 19. A move of the OpenBSD partition (Phase 14): v on its row says that
# the disklabel and letters move with it; "end" queues it, with each
# letter at its new place, and the steps end with installboot.
start 80 24 screen-256color en_US.UTF-8 -f "obsd-boot.img"
keys Down Down v
check move-openbsd-form
keys e n d Enter
check move-openbsd-queued
keys a
check move-openbsd-steps
keys Escape q q y

# 20. A logical entry (Phase 15): n on the free space in the extended
# entry opens "new logical entry", with the number it gets; the steps
# show the extended boot records that Apply writes.
start 80 24 screen-256color en_US.UTF-8 -f "mbr-logical.img"
keys Down Down Down Down Down n
check logical-form
keys Enter
check logical-queued
keys a
check logical-steps
keys Escape q q y

# 21. With no terminal, disktool says so and stops.
n=$((n + 1))
if ./disktool -f "$I/gpt-efi.img" </dev/null >"$tmp/notty.out" 2>&1 ||
    ! grep -q 'needs a terminal' "$tmp/notty.out"; then
	echo "FAIL notty:" >&2
	cat "$tmp/notty.out" >&2
	fail=$((fail + 1))
fi

if [ "$gold" -eq 1 ]; then
	[ "$fail" -eq 0 ] || exit 1
	echo "test_tui: wrote the golden screens"
	exit 0
fi
if [ "$fail" -ne 0 ]; then
	echo "test_tui: $fail of $n screens differ" >&2
	exit 1
fi
echo "test_tui: $n screens match their golden output"
