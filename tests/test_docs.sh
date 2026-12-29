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
# The README, the manual and the documents in docs/ against the code and
# the rules of docs/writing.md: sentence lengths, the commands, operations
# and keys, retired words, named files, links and spelling.
set -eu
cd "$(dirname "$0")/.."
prog=disktool
man=disktool.8
docs="README.md docs/*.md"
man_words=2000
fail=0
problem() { printf 'documentation check failed: %s\n' "$*" >&2; fail=1; }

# Sentences of at most 25 words; steps of one sentence of at most 20.
long=$(awk -f tests/md_prose.awk README.md |
    awk -v limit=25 -v name=README.md -f tests/sentence_check.awk)
[ -z "$long" ] || problem "$long"
long=$(awk -v steps=1 -f tests/md_prose.awk README.md |
    awk -v limit=20 -v most=1 -v name="README.md step" -f tests/sentence_check.awk)
[ -z "$long" ] || problem "$long"
[ "$(awk -f tests/md_prose.awk README.md | grep -c .)" -ge 10 ] ||
    problem "too little prose read from README.md"

# The manual as people read it: man_text is the whole rendered page on one
# line, man_prose its prose (tests/man_prose.awk), one paragraph per line.
if command -v mandoc >/dev/null 2>&1; then
	mandoc -T lint -W warning "$man" >&2 ||
	    problem "mandoc -T lint finds faults in $man"
	man_text=$(mandoc -T ascii "$man" | col -bx | tr -s ' \t\n' '   ')
	man_prose=$(sed '/^\.Bd -literal/,/^\.Ed/d; /^\.Dl /d' "$man" |
	    mandoc -T ascii | col -bx | awk -f tests/man_prose.awk)
	[ "$(printf '%s\n' "$man_prose" | grep -c .)" -ge 20 ] ||
	    problem "too little prose read from $man"
	long=$(printf '%s\n' "$man_prose" |
	    awk -v limit=25 -v name="$man" -f tests/sentence_check.awk)
	[ -z "$long" ] || problem "$long"
	words=$(printf '%s\n' "$man_prose" | wc -w | tr -d ' ')
	[ "$words" -le "$man_words" ] ||
	    problem "$man has $words words of prose, more than $man_words"
else
	echo "test_docs: no mandoc, so the manual is checked as written"
	man_text=$(cat "$man")
	words=unchecked
fi

# Every command is in the README's table of commands and in the manual.
commands=$(sed -n 's/.*strcmp(argv\[1\], "\([a-z]*\)") == 0)$/\1/p' src/main.c)
[ "$(printf '%s\n' "$commands" | grep -c .)" -ge 4 ] ||
    problem "commands not read from src/main.c: $commands"
for command in $commands; do
	grep -qE "^\| \`$command\` " README.md ||
	    problem "$command is not in the README's table of commands"
	grep -qE "^\.(It )?Cm $command( |\$)" "$man" ||
	    problem "$command is not in $man"
done

# Every operation is in the README's table of operations and in the
# manual's list.
operations=$(sed -n 's/^[[:space:]]*{ "\([a-z-]*\)", DT_OP_.*/\1/p' src/ops.c)
[ "$(printf '%s\n' "$operations" | grep -c .)" -ge 15 ] ||
    problem "operations not read from src/ops.c: $operations"
for op in $operations; do
	grep -qE "^\| \`$op\` " README.md ||
	    problem "$op is not in the README's table of operations"
	grep -qE "^\.(It )?Cm $op( |\$)" "$man" ||
	    problem "$op is not in the list of operations of $man"
done

# Every key of the screen's help (src/tui.c) is in "The screen" of the
# manual.
keys=$(awk '/help_text\[\] = \{/ { on = 1; next } on && /^};/ { exit }
    on && /^\t"[a-z?][^":A-Z]*: / { s = $0; sub(/^\t"/, "", s); sub(/: .*/, "", s)
	n = split(s, k, ", "); for (i = 1; i <= n; i++) print k[i] }' src/tui.c)
[ "$(printf '%s\n' "$keys" | grep -c .)" -ge 20 ] ||
    problem "keys not read from src/tui.c: $keys"
screen=" $(sed -n '/^\.Ss The screen/,/^\.Ss Operations/p' "$man" |
    tr ',\n' '  ' | tr -s ' ') "
while IFS= read -r key; do
	case $screen in
	*" $key "*) ;;
	*) problem "the key \"$key\" is not in \"The screen\" of $man" ;;
	esac
done <<EOF
$keys
EOF

# Named files exist, but for the sources of OpenBSD that the plan names,
# the files of its first design (cli.c, dev.c, img.c), and restore.sh,
# which Apply writes in each backup.
for name in $(grep -ohE '`[A-Za-z0-9_./-]+\.(c|h|sh|awk|md|fish|8)`' $docs | tr -d '`' | sort -u); do
	case $name in
	editor.c | subr_disk.c | */subr_disk.c | softraidvar.h | pass5.c | */editor.c) continue ;;
	cli.c | dev.c | img.c | restore.sh) continue ;;
	esac
	[ -e "$name" ] || [ -e "src/$name" ] || [ -e "tests/$name" ] ||
	    [ -e "tests/root/$name" ] || [ -e "docs/$name" ] ||
	    problem "$name is named but does not exist"
done

# Links resolve, from the document that holds them.
for file in $docs; do
	for link in $(grep -oE '\]\([^)#]+' "$file" | sed 's/^](//' | grep -v '^https\{0,1\}:' || true); do
		[ -e "$(dirname "$file")/$link" ] || problem "$file links to $link"
	done
done

# UK spelling, but for names that cannot change, in what people read: the
# README, the manual, the fish descriptions and the code's string literals.
american='rganiz|ecogniz|ynchroniz|ehavior|olor|nalyz|nitializ|ormaliz|anceled|center'
if grep -nE "$american" README.md "$prog.fish" >&2 ||
    grep -noE '"([^"\\]|\\.)*"' src/*.c | grep -E "$american" >&2 ||
    printf '%s\n' "$man_text" | grep -oE "[^ ]*($american)[^ ]*" >&2; then
	problem "the README, the manual, $prog.fish or a message uses an American spelling"
fi

# Retired words (docs/writing.md) stay out of what people read: the code's
# string literals, the descriptions of the fish completions, the manual and
# the README.
retired=$(awk '/^## Retired words/ { on = 1; next } /^## / { on = 0 }
    on && /^\| `/ { sub(/^\| `/, ""); sub(/`.*/, ""); print }' docs/writing.md)
[ "$(printf '%s\n' "$retired" | grep -c .)" -ge 2 ] ||
    problem "retired words not read from writing.md: $retired"
set --
while IFS= read -r retired_word; do
	[ -n "$retired_word" ] && set -- "$@" -e "$retired_word"
done <<EOF
$retired
EOF
found=$( { grep -noE '"([^"\\]|\\.)*"' src/*.c;
    grep -HnoE -e "-d '[^']*'" "$prog.fish"; grep -n '' README.md; } |
    grep -iF "$@" || true)
found=$found$(printf '%s\n' "$man_text" | grep -oiF "$@" | sed "s|^|$man: |" ||
    true)
[ -z "$found" ] || problem "retired words (docs/writing.md): $found"

# The limits writing.md gives are the limits this test uses.
for limit in 20 25; do
	grep -qF "limit=$limit " tests/test_docs.sh ||
	    problem "test_docs.sh does not check the limit of $limit words"
	grep -qF "at most $limit words" docs/writing.md ||
	    problem "writing.md does not give the limit of $limit words"
done
grep -qF "at most $man_words words" docs/writing.md ||
    problem "writing.md does not give the manual's limit of $man_words words"

[ "$fail" = 0 ] || exit 1
echo "documentation checks passed: sentences, the manual's $words words," \
    "$(printf '%s\n' "$commands" | grep -c .) commands," \
    "$(printf '%s\n' "$operations" | grep -c .) operations," \
    "$(printf '%s\n' "$keys" | grep -c .) keys, files, links, spelling," \
    "retired words, limits"
