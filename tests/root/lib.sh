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
# lib.sh: functions of the root tests, for sh(1) "." only. They use SU,
# vnd, tmp and bad() of the test that loads them.

# Label rows of disktool show: letter offset size fstype.
dt_label() {
	awk '/^  disklabel in sector/ { f = 1; next }
	    f && /^  [a-p] / { print $1, $3, $4, $2 }'
}
bsd_label() {
	awk '$1 ~ /^[a-p]:$/ { sub(":", "", $1); print $1, $3, $2, $4 }'
}
dt_outer() {
	awk '/^  (disklabel in|no disklabel)/ { exit }
	    /^  [0-9]+\*? / {
		i = $1; sub(/\*/, "", i)
		s = substr($0, 28, 12) + 0; z = substr($0, 41, 12) + 0
		print i, s, z
	    }'
}
bsd_outer() {
	awk '/^Offset:/ { t++; next }
	    /^[ *]*[0-9]+: / {
		i = $1; gsub(/[*:]/, "", i); i += 0
		b = substr($0, index($0, "[") + 1); sub(/\].*/, "", b)
		split(b, c, ":"); s = c[1] + 0; z = c[2] + 0
		if (z == 0) next
		if (t > 1) { if (i != 0) next; i = t + 2 }
		print i, s, z
	    }'
}

# tables FILE: the tables in "disktool show -v" output, with no
# filesystems (a restore puts back tables, not data).
tables() {
	{ head -1 "$1" | sed 's/.*), //'; dt_outer <"$1"; echo label
	    dt_label <"$1"; }
}

# rule7: fdisk and disklabel read what disktool shows.
rule7() {
	$SU ./disktool show -v "$vnd" >"$tmp/show.out"
	if grep -q '^  disklabel in sector' "$tmp/show.out"; then
		dt_label <"$tmp/show.out" | sort >"$tmp/dt.label"
		$SU disklabel "$vnd" 2>/dev/null | bsd_label | sort \
		    >"$tmp/bsd.label"
		# A disk that has grown, with no label written since: the
		# kernel gives c the size of the disk, and disktool shows the
		# c on the disk, with a warning.
		if grep -q 'before the end of the disk .*may have grown' \
		    "$tmp/show.out"; then
			grep -v '^c ' "$tmp/dt.label" >"$tmp/l"
			mv "$tmp/l" "$tmp/dt.label"
		fi
		# Every row that disktool shows is in disklabel(8).
		if comm -23 "$tmp/dt.label" "$tmp/bsd.label" | grep -q .; then
			bad "disklabel(8) differs"
			diff -u "$tmp/bsd.label" "$tmp/dt.label" >&2
		fi
	fi
	if ! head -1 "$tmp/show.out" | grep -q ', no table$'; then
		dt_outer <"$tmp/show.out" | sort >"$tmp/dt.outer"
		$SU fdisk "$vnd" | bsd_outer | sort >"$tmp/bsd.outer"
		if ! cmp -s "$tmp/dt.outer" "$tmp/bsd.outer"; then
			bad "fdisk(8) differs"
			diff -u "$tmp/bsd.outer" "$tmp/dt.outer" >&2
		fi
	fi
}
