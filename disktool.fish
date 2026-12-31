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
# fish completions for disktool(8). make install puts this file in
# /usr/local/share/fish/vendor_completions.d, where fish finds the
# completions of the programs it does not come with. It needs fish 3.7 or
# later, for commandline -x.
#
# tests/test_fish.sh checks that each command and each option of the
# program is here, and tries the completions with fish if it is installed.

# The options of each command: its getopt(3) string in src/main.c. The
# screen has no command word ("").
function __disktool_optstring
    switch "$argv[1]"
        case ''
            echo f:S:
        case show
            echo f:S:v
        case apply
            echo f:nS:
        case resume
            echo f:
        case find
            echo af:S:
    end
end

# Reads the words before the cursor as disktool and getopt(3) do. Prints,
# one a line: the command ("" for the screen), "yes" when -f is given,
# "yes" while options can still come, the number of arguments after the
# options, then each of them.
function __disktool_parse
    set -l words (commandline -xpc)
    set -l command
    set -l i 2
    if contains -- "$words[2]" show apply restore resume find
        set command $words[2]
        set i 3
    end
    set -l image no
    set -l options yes
    set -l args
    set -l optstring (string split '' -- (__disktool_optstring "$command"))
    while test $i -le (count $words)
        set -l word $words[$i]
        set i (math $i + 1)
        if test $options = no
            set -a args $word
        else if test "$word" = --
            set options no
        else if test "$word" = -; or not string match -q -- '-*' $word
            # getopt(3) stops at the first word that is not an option
            set options no
            set -a args $word
        else
            # A word of options, such as -vf: a letter that takes a value
            # takes the rest of the word, or else the next word
            set -l letters (string split '' -- (string sub -s 2 -- $word))
            for j in (seq (count $letters))
                set -l k (contains -i -- $letters[$j] $optstring)
                test -n "$k" -a "$letters[$j]" != ":"; or continue
                set -l next $optstring[(math $k + 1)]
                test "$next" = ":"; or continue
                test $letters[$j] = f; and set image yes
                if test -z (string sub -s (math $j + 2) -- $word)
                    set i (math $i + 1)
                end
                break
            end
        end
    end
    printf '%s\n' "$command" $image $options (count $args) $args
end

# True when the command is one of those given ("" for the screen), and
# options can still come.
function __disktool_using
    set -l p (__disktool_parse)
    contains -- "$p[1]" $argv; and test "$p[3]" = yes
end

# True when no command word and no argument is given yet: a command, or
# the options and disks of the screen, can come.
function __disktool_first
    test (count (commandline -xpc)) -eq 1
end

# True when the command is the first argument, -f is given or not as the
# second says (yes, no, or any), and the number of arguments after the
# options is the third.
function __disktool_args
    set -l p (__disktool_parse)
    test "$p[1]" = "$argv[1]"; or return 1
    test "$argv[2]" = any; or test "$p[2]" = $argv[2]; or return 1
    test "$p[4]" = $argv[3]
end

# True when the command takes any number of disks, and is the first
# argument ("" for the screen).
function __disktool_disks_of
    set -l p (__disktool_parse)
    test "$p[1]" = "$argv[1]"
end

# True where resume takes finish or back: after the disk, or first with -f.
function __disktool_resume_action
    __disktool_args resume no 0; or __disktool_args resume no 1; or __disktool_args resume yes 0
end

# The disks of this machine, as disktool lists them: hw.disknames,
# without CD, RAM and floppy disks.
function __disktool_disks
    for d in (string split , -- (command sysctl -n hw.disknames 2>/dev/null))
        set -l name (string replace -r ':.*' '' -- $d)
        string match -qr '^(cd|rd|fd)' -- $name; and continue
        test -n "$name"; and printf '%s\t%s\n' $name disk
    end
end

# The backups that Apply saved, for restore.
function __disktool_backups
    for dir in /var/backups/disktool/*/
        printf '%s\t%s\n' (string trim -r -c / -- $dir) backup
    end
end

complete -c disktool -f

# Before the command
complete -c disktool -n __disktool_first -s V -d 'show the version'

# The commands
complete -c disktool -n __disktool_first -a show -d 'print the disks as text'
complete -c disktool -n __disktool_first -a apply -d 'check and apply the operations of a FILE'
complete -c disktool -n __disktool_first -a restore -d 'put back the tables of a backup'
complete -c disktool -n __disktool_first -a resume -d 'finish a move that was stopped, or put it back'
complete -c disktool -n __disktool_first -a find -d 'look for lost partitions, and print the lines that bring them back'

# The options of the commands
complete -c disktool -n '__disktool_using "" show apply resume find' -s f -r -F -d 'a disk image'
complete -c disktool -n '__disktool_using "" show apply find' -s S -x -a '512 4096' -d 'the sector size of the disk image'
complete -c disktool -n '__disktool_using find' -s a -d 'read the whole disk, not only the free space'
complete -c disktool -n '__disktool_using show' -s v -d 'more about each partition'
complete -c disktool -n '__disktool_using apply' -s n -d 'check and print the steps, but write nothing'

# The arguments after the options
complete -c disktool -n '__disktool_disks_of ""' -a '(__disktool_disks)'
complete -c disktool -n '__disktool_disks_of show' -a '(__disktool_disks)'
complete -c disktool -n '__disktool_args apply no 0' -a '(__disktool_disks)'
complete -c disktool -n '__disktool_args apply no 1' -F -d FILE
complete -c disktool -n '__disktool_args apply yes 0' -F -d FILE
complete -c disktool -n '__disktool_args find no 0' -a '(__disktool_disks)'
complete -c disktool -n '__disktool_args restore any 0' -a '(__disktool_backups)'
complete -c disktool -n '__disktool_args restore any 0' -a '(__fish_complete_directories)'
complete -c disktool -n '__disktool_args restore any 1' -a '(__disktool_disks)'
complete -c disktool -n '__disktool_args restore any 1' -F
complete -c disktool -n '__disktool_args resume no 0' -a '(__disktool_disks)'
complete -c disktool -n __disktool_resume_action -a finish -d 'copy the rest, then write the tables'
complete -c disktool -n __disktool_resume_action -a back -d 'put the copied pieces back'
