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
# disktool.fish against the program. Each command of main() in
# src/main.c and each option of its getopt(3) string is completed, and the
# file's copy of each getopt string is the program's. Where fish is
# installed, fish reads the file and gives the expected completions for
# command lines, with a sysctl(8) of the test that names the disks.
set -u
cd "$(dirname "$0")/.." || exit 1
file=disktool.fish
fail=0
lines=0
problem() { printf 'test_fish: %s\n' "$*" >&2; fail=1; }
export LC_ALL=C

commands=$(sed -n 's/.*strcmp(argv\[1\], "\([a-z]*\)") == 0)$/\1/p' src/main.c)
[ "$(printf '%s\n' "$commands" | grep -c .)" -ge 4 ] ||
    problem "commands not read from src/main.c: $commands"

# The getopt(3) string of a command ("" for the screen), as the program
# has it: in open_sources() or getopt() of its cmd_ function.
optstring_c() {
	awk -v c="${1:-tui}" '
	    /^cmd_[a-z]+\(/ { f = $0; sub(/^cmd_/, "", f); sub(/\(.*/, "", f) }
	    f == c && /open_sources\(argc, argv, "|getopt\(argc, argv, "/ {
		s = $0; sub(/^[^"]*"/, "", s); sub(/".*/, "", s); print s; exit
	    }' src/main.c
}

# The getopt(3) string of a command, as __disktool_optstring has it.
optstring_fish() {
	awk -v c="$1" -v q="'" '/^function __disktool_optstring/ { on = 1 }
	    on && /^end/ { exit }
	    on && $1 == "case" { w = $2; gsub(q, "", w); want = (w == c) }
	    on && want && $1 == "echo" { print $2; exit }' "$file"
}

# The option letters a command ("" for the screen) is completed with.
letters_fish() {
	awk -v c="$1" -v q="'" '
	index($0, "-n " q "__disktool_using ") == 0 { next }
	{
		cond = substr($0, index($0, "__disktool_using ") + 17)
		cond = substr(cond, 1, index(cond, q) - 1)
		n = split(cond, cs, " ")
		if (!match($0, / -s [^ ]/))
			next
		letter = substr($0, RSTART + 4, 1)
		for (i = 1; i <= n; i++) {
			w = cs[i]
			gsub(/"/, "", w)
			if (w == c)
				print letter
		}
	}' "$file"
}

# The letters of a getopt(3) string, one a line, sorted.
letters_of() {
	printf '%s' "$1" | tr -d ':' | fold -w 1 | sort
}

options=0
for command in "" $commands; do
	if [ -n "$command" ]; then
		grep -q "^complete -c disktool -n __disktool_first -a $command -d " \
		    "$file" || problem "$file does not complete the command $command"
	fi
	c=$(optstring_c "$command")
	f=$(optstring_fish "$command")
	[ "$c" = "$f" ] || problem "${command:-the screen}: the getopt string is" \
	    "\"$c\", but $file has \"$f\""
	want=$(letters_of "$c" | tr -d '\n')
	have=$(letters_fish "$command" | sort | tr -d '\n')
	[ "$want" = "$have" ] || problem "${command:-the screen}: the options" \
	    "are \"$want\", but $file completes \"$have\""
	options=$((options + ${#want}))
done
[ -n "$(optstring_c "")" ] || problem "no getopt string for the screen"
n=$(printf '%s\n' "$commands" | grep -c .)

if ! command -v fish >/dev/null 2>&1; then
	[ "$fail" = 0 ] || exit 1
	echo "test_fish: no fish, so only the tables were checked: $n commands, $options options"
	exit 0
fi

fish --no-execute "$file" || problem "fish cannot read $file"
if command -v fish_indent >/dev/null 2>&1; then
	fish_indent --check "$file" ||
	    problem "$file is not laid out as fish_indent lays it out"
fi

tmp=$(mktemp -d /tmp/disktool-fish.XXXXXXXXXX) || exit 1
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/bin" "$tmp/completions" "$tmp/none" "$tmp/work" "$tmp/work/dir"
cat >"$tmp/bin/sysctl" <<'EOF'
#!/bin/sh
[ "$*" = "-n hw.disknames" ] && echo 'sd0:1234567890abcdef,cd0:,sd1:,vnd0:,rd0:'
EOF
chmod +x "$tmp/bin/sysctl"
cp "$file" "$tmp/completions/"
: >"$tmp/work/disk.img"
: >"$tmp/work/new.ops"

# What fish completes for the command line $1, in $tmp/work, with only
# this file's completions: one a line, with its description after a tab.
# fish sources the file: fish 4.2 does not autoload completions for
# complete -C in fish -c. fish_complete_path is an empty directory, so no
# installed copy is loaded beside it.
completions() {
	(cd "$tmp/work" && env PATH="$tmp/bin:$PATH" \
	    XDG_CONFIG_HOME="$tmp/config" XDG_DATA_HOME="$tmp/data" \
	    fish --no-config -c \
	    'set fish_complete_path $argv[1]; source $argv[3]; complete -C $argv[2]' \
	    "$tmp/none" "$1" "$tmp/completions/$file") 2>"$tmp/err"
	[ ! -s "$tmp/err" ] ||
	    problem "\"$1\": fish wrote errors: $(cat "$tmp/err")"
}

# The completions for the command line $1 must be $2: the words only,
# sorted, separated by spaces.
expect() {
	lines=$((lines + 1))
	got=$(completions "$1" | cut -f 1 | sort | tr '\n' ' ')
	got=${got% }
	[ "$got" = "$2" ] || problem "\"$1\" gives \"$got\", not \"$2\""
}

# The completions for the command line $1 must hold the word $2.
expect_has() {
	lines=$((lines + 1))
	completions "$1" | cut -f 1 | grep -qxF -- "$2" ||
	    problem "\"$1\" does not give \"$2\""
}

disks="sd0 sd1 vnd0"
files="dir/ disk.img new.ops"
expect "disktool " "apply find restore resume sd0 sd1 show vnd0"
expect "disktool -" "-S -V -f"
for command in $commands; do
	expect "disktool $command -" "$(letters_of "$(optstring_c "$command")" |
	    sed 's/^/-/' | sort | tr '\n' ' ' | sed 's/ $//')"
done

# The screen and show: any number of disks, also after an image; getopt(3)
# stops at the first disk.
expect "disktool sd0 " "$disks"
expect "disktool sd0 -" ""
expect "disktool -f disk.img " "$disks"
expect "disktool -S 4096 -fdisk.img " "$disks"
expect "disktool show -v " "$disks"
expect "disktool -f " "$files"
expect "disktool show -S " "4096 512"

# apply: a disk, then FILE; with -f, FILE at once.
expect "disktool apply " "$disks"
expect "disktool apply -n " "$disks"
expect "disktool apply sd1 " "$files"
expect "disktool apply -f disk.img " "$files"
expect "disktool apply -nf disk.img " "$files"
expect "disktool apply sd1 new.ops " ""

# find: a disk; with -f, nothing more.
expect "disktool find " "$disks"
expect "disktool find -a " "$disks"
expect "disktool find sd0 " ""
expect "disktool find -af disk.img " ""

# resume: a disk, then finish or back; with -f, finish or back at once.
expect "disktool resume " "back finish $disks"
expect "disktool resume sd0 " "back finish"
expect "disktool resume -f disk.img " "back finish"
expect "disktool resume sd0 finish " ""
completions "disktool resume sd0 " | grep -q "^back	put the copied pieces back\$" ||
    problem "resume: back does not have its description"

# restore: a backup folder, then a disk or an image.
expect_has "disktool restore " "dir/"
expect "disktool restore dir " "dir/ disk.img new.ops sd0 sd1 vnd0"

[ "$fail" = 0 ] || exit 1
echo "test_fish: $n commands, $options options, $lines command lines completed as expected"
