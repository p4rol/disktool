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
# test_hotplug.sh: disks that come and go while the screen runs (Phase 11,
# D21 to D26). The screen shows all disks, in tmux(1), with the test build;
# vnconfig(8) attaches and detaches a vnd(4) disk under it, as a USB stick
# comes and goes. It checks:
#   1. a new disk: the pop-up, and its own tab, selected;
#   2. a disk that goes with an empty queue: its tab closes;
#   3. a disk that goes with a queue: the tab stays, "unplugged", and
#      Apply refuses it;
#   4. the same disk back (its DUID): the tab is as before;
#   5. a different disk under that name: a question; no keeps the old
#      queue, and an undo of it shows the new disk;
#   6. yes takes the old queue out at once.
# The screen only reads; the queues are never applied.
#
# Needs root (doas) and tmux, and changes nothing but a vnd device and files
# in its own temporary folder. Run it only in the test VM (plan D7), with
# DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_hotplug: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
if ! command -v tmux >/dev/null 2>&1; then
	echo "test_hotplug: no tmux(1): skipped"
	exit 0
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_hotplug: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_hotplug: $vnd is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-hotplug.XXXXXXXXXX) || exit 1
sock=disktool-hotplug-$$
cleanup() {
	tmux -L "$sock" kill-server 2>/dev/null
	$SU vnconfig -u "$vnd" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

# Two images with their own DUIDs: gpt-efi (a GPT) and mbr-basic (an MBR).
if ! DISKTOOL_KEEP="$tmp/img" sh tests/test_show.sh -k >"$tmp/show.out" 2>&1
then
	echo "test_hotplug: the images cannot be made" >&2
	cat "$tmp/show.out" >&2
	exit 1
fi
gpt=$tmp/img/gpt-efi.img
mbr=$tmp/img/mbr-basic.img

DT="$SU env DISKTOOL_TEST_DISKS=$vnd DISKTOOL_BACKUPS=$tmp/backups \
DISKTOOL_FSTAB=$tmp/fstab ./disktool-test"
fail=0
n=0
name=setup
bad() {
	echo "FAIL $name: $*" >&2
	fail=$((fail + 1))
}

pane() { tmux -L "$sock" capture-pane -p -t dt; }
k() { tmux -L "$sock" send-keys -t dt "$@"; sleep 1; }
# The watcher reads every 2 seconds, and the screen its pipe 4 times a
# second: 4 seconds are enough.
plug() { $SU vnconfig "$vnd" "$1" || exit 1; sleep 4; }
unplug() { $SU vnconfig -u "$vnd" || exit 1; sleep 4; }
says() {	# says TEXT: the screen shows TEXT
	if ! pane | grep -q "$1"; then
		bad "the screen does not say \"$1\""
		pane >&2
	fi
}
header() {	# header TEXT: the first line shows TEXT
	if ! pane | head -1 | grep -q "$1"; then
		bad "the header does not say \"$1\""
		pane >&2
	fi
}
status() {	# status TEXT: the status line (above the keys) shows TEXT
	if ! pane | tail -2 | head -1 | grep -q "$1"; then
		bad "the status line does not say \"$1\""
		pane >&2
	fi
}

tmux -L "$sock" -f /dev/null new-session -d -s dt -x 100 -y 40 \
    "$DT; echo exit \$?; sleep 600"
sleep 4

# 1. A new disk: the pop-up, then its tab is the one on the screen.
name=new
n=$((n + 1))
plug "$gpt"
says "new disk"
says "$vnd was attached"
says "a GPT with 2 entries"
says "It has its own tab now"
k Enter
header "disktool  $vnd "

# 2. It goes with an empty queue: its tab closes.
name=gone
n=$((n + 1))
unplug
says "disk unplugged"
says "$vnd was unplugged: its tab is closed"
k Enter
pane | head -1 | grep -q "disktool  $vnd " && bad "the tab of $vnd stays"

# 3. It goes with a queue: the tab stays, unplugged; Apply refuses it.
name=queue
n=$((n + 1))
plug "$gpt"
k Enter
k Down d
says "queue (1)"
unplug
says "Its queue (1 operation) stays"
k Enter
header "disktool  $vnd .* unplugged"
status "$vnd is unplugged"
k a
status "no Apply: $vnd is unplugged"

# 4. The same disk back: the queue is checked again, and stays.
name=back
n=$((n + 1))
plug "$gpt"
says "disk back"
says "$vnd is back: the same disk"
k Enter
pane | head -1 | grep -q "unplugged" && bad "$vnd is still unplugged"
says "queue (1)"

# 5. A different disk under the name: no keeps the old queue; when it is
# undone, the new disk shows.
name=different-no
n=$((n + 1))
unplug
k Enter
plug "$mbr"
says "a different disk"
says "Take out the queue of the"
k n
says "the queue of the old disk"
k Enter
header "unplugged"
k u
header "disktool  $vnd .* MBR"
status "the disk that is there now shows"

# 6. Yes takes the old queue out at once.
name=different-yes
n=$((n + 1))
k Down Down d
says "queue (1)"
unplug
k Enter
plug "$gpt"
says "a different disk"
k y
says "the new disk is shown"
k Enter
header "disktool  $vnd .* GPT"
says "queue: empty"

k q
sleep 1
pane | grep -q '^exit 0$' || bad "the screen does not exit 0"
if [ "$fail" -ne 0 ]; then
	echo "test_hotplug: $fail failures in $n tests" >&2
	exit 1
fi
echo "test_hotplug: $n tests passed"
