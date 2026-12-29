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
# test_progress.sh: the progress line of Apply (Phase 10). A script stands
# in for a slow tool: it prints a line, sleeps 3 seconds, and prints a
# line. With the output to a file, the output is as in 1.0.0, byte for
# byte. On a terminal (script(1)), the progress line shows after 2
# seconds, goes before each line of the tool, and goes at the end. No
# root, no disk.
set -u
cd "$(dirname "$0")/.." || exit 1
tmp=$(mktemp -d /tmp/disktool-progress.XXXXXXXXXX) || exit 1
trap 'rm -rf "$tmp"' 0
trap 'exit 1' 1 2 15
fail=0
n=0

printf '%s\n' '#!/bin/sh' 'echo "first line"' 'sleep 3' 'echo "second line"' \
    >"$tmp/slow"
chmod +x "$tmp/slow"

# 1. To a file: the command, then the output of the tool, and no more.
n=$((n + 1))
./tests/test_unit run "$tmp/slow" disk0 >"$tmp/file.out" 2>&1
if ! printf '   $ slow disk0\nfirst line\nsecond line\n' |
    cmp -s - "$tmp/file.out"; then
	echo "FAIL file:" >&2
	od -c "$tmp/file.out" >&2
	fail=$((fail + 1))
fi

# 2. On a terminal. script(1) stops when its input ends: sleep holds it.
n=$((n + 1))
if ! command -v script >/dev/null 2>&1; then
	echo "test_progress: no script(1): the terminal test is skipped"
else
	sleep 6 | script -c "./tests/test_unit run $tmp/slow disk0" \
	    "$tmp/tty.out" >/dev/null 2>&1
	cr=$(printf '\r')
	blank="$cr$(printf '%14s' '')$cr"
	tr -d '\n' <"$tmp/tty.out" >"$tmp/tty.one"
	if ! grep -q "first line${cr}slow disk0: 2s" "$tmp/tty.one" ||
	    ! grep -q "disk0: [0-9]s${blank}second line" "$tmp/tty.one" ||
	    ! grep -q "disk0: [0-9]s${blank}Script done" "$tmp/tty.one"; then
		echo "FAIL terminal:" >&2
		od -c "$tmp/tty.out" >&2
		fail=$((fail + 1))
	fi
fi

if [ "$fail" -ne 0 ]; then
	echo "test_progress: $fail of $n checks failed" >&2
	exit 1
fi
echo "test_progress: $n checks passed"
