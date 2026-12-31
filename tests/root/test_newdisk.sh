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
# test_newdisk.sh: a new disk in one step (plan, Phase 7), with the test
# build, on vnd(4) disks: init, the automatic layout, newfs, the fstab
# file and installboot, as the "n" screen queues them. For each disk:
#   1. disktool apply writes it, and fdisk(8) and disklabel(8) read the
#      tables that disktool shows (rule 7);
#   2. sector 0 holds the boot code of /usr/mdec/mbr;
#   3. fsck_ffs -n passes on each FFS partition of the layout;
#   4. the fstab file has a line for each partition, with the DUID of
#      the new label, and is the text that apply shows;
#   5. installboot put its files on the disk: BOOTX64.EFI on the EFI
#      system partition (GPT), or /boot on a and biosboot in the first
#      sector of the OpenBSD partition (MBR).
# Also: the layout on a disk with no table; an MBR over a GPT with no
# entries clears the GPT headers; apply refuses an fstab file that is
# there, and installboot on a disk with no table, before it writes.
# The boot test (a machine that starts from such a disk) is in the plan.
#
# Needs root (doas) and changes nothing but a vnd device, /mnt and files
# in its own temporary folder. Run it only in the test VM (plan D7), with
# DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_newdisk: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
vnd=${VND:-vnd0}
case $vnd in
vnd[0-9]) ;;
*)	echo "test_newdisk: $vnd is not a vnd device" >&2; exit 1 ;;
esac
if $SU vnconfig -l 2>/dev/null | grep -q "^$vnd: covering"; then
	echo "test_newdisk: $vnd is in use" >&2
	exit 1
fi

tmp=$(mktemp -d /tmp/disktool-newdisk.XXXXXXXXXX) || exit 1
cleanup() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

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

# The temporary folders of installboot: none must be left.
tmpdirs() {
	ls -d /tmp/disktool.?????????? 2>/dev/null
}
tmpdirs >"$tmp/tmpdirs.before"

# blank MB: a sparse disk of MB megabytes on the vnd.
blank() {
	rm -f "$tmp/d.img"
	dd if=/dev/zero of="$tmp/d.img" bs=1m count=0 seek="$1" 2>/dev/null
	$SU vnconfig "$vnd" "$tmp/d.img" || exit 1
}
detach() {
	$SU umount /mnt 2>/dev/null
	$SU vnconfig -u "$vnd"
}

# sector N FILE: sector N of the vnd into FILE.
sector() {
	$SU dd if="/dev/r${vnd}c" of="$2" bs=512 skip="$1" count=1 \
	    2>/dev/null
}

# bootcode: the first 446 bytes of sector 0 are those of /usr/mdec/mbr.
bootcode() {
	sector 0 "$tmp/s0"
	dd if="$tmp/s0" of="$tmp/s0.code" bs=446 count=1 2>/dev/null
	dd if=/usr/mdec/mbr of="$tmp/mbr.code" bs=446 count=1 2>/dev/null
	cmp -s "$tmp/s0.code" "$tmp/mbr.code" ||
	    bad "sector 0 does not hold the boot code of /usr/mdec/mbr"
}

# signature N: sector N ends in 55 aa (biosboot, or a boot sector).
signature() {
	sector "$1" "$tmp/sig"
	s=$(dd if="$tmp/sig" bs=1 skip=510 count=2 2>/dev/null |
	    od -An -tx1 | tr -d ' \n')
	[ "$s" = 55aa ] || bad "sector $1 has no boot sector signature ($s)"
	cmp -s "$tmp/sig" /usr/mdec/mbr && bad "sector $1 holds the MBR code"
}

# ffs_ok: fsck_ffs -n passes on each FFS letter of the label.
ffs_ok() {
	k=0
	for l in $($SU disklabel "$vnd" 2>/dev/null |
	    awk '$1 ~ /^[a-p]:$/ && $4 == "4.2BSD" { sub(":", "", $1); print $1 }'); do
		k=$((k + 1))
		if ! $SU fsck_ffs -n "/dev/r$vnd$l" >"$tmp/fsck.out" 2>&1; then
			bad "fsck_ffs -n on $l fails"
			cat "$tmp/fsck.out" >&2
		fi
	done
	[ "$k" -eq "$1" ] || bad "$k FFS partitions, not $1"
}

# fstab_ok FILE: FILE is the text that apply shows, has one line for each
# 4.2BSD and swap letter, and each line has the DUID of the label.
fstab_ok() {
	if ! [ -f "$1" ]; then
		bad "no fstab file"
		return
	fi
	# The last of the two: the steps before the question show <new duid>.
	awk '/^   the fstab of the new system/ { f = 1; t = ""; next }
	    f && /^     / { sub(/^     /, ""); t = t $0 "\n"; next }
	    { f = 0 } END { printf "%s", t }' \
	    "$tmp/apply.out" >"$tmp/fstab.shown"
	cmp -s "$1" "$tmp/fstab.shown" || {
		bad "the fstab file is not the text that apply shows"
		diff -u "$tmp/fstab.shown" "$1" >&2
	}
	duid=$($SU disklabel "$vnd" | awk '$1 == "duid:" { print $2 }')
	$SU disklabel "$vnd" | awk -v d="$duid" '$1 ~ /^[a-p]:$/ &&
	    ($4 == "4.2BSD" || $4 == "swap") { sub(":", "", $1); print d "." $1 }' |
	    sort >"$tmp/want.dev"
	awk '{ print $1 }' "$1" | sort >"$tmp/got.dev"
	cmp -s "$tmp/want.dev" "$tmp/got.dev" || {
		bad "the fstab lines are not the letters of the label"
		diff -u "$tmp/want.dev" "$tmp/got.dev" >&2
	}
	head -1 "$1" | grep -q ' none swap sw$' || bad "swap is not first"
	grep -Eq "^$duid\\.a / ffs rw(,wxallowed)? 1 1\$" "$1" || bad "no line for /"
	[ "$(stat -f %Lp "$1")" = 644 ] || bad "the fstab file is not 0644"
}

# apply_ok QUEUE: apply writes QUEUE.
apply_ok() {
	if ! echo "$vnd" | $DT apply "$vnd" "$1" >"$tmp/apply.out" 2>&1
	then
		bad "apply fails"
		tail -5 "$tmp/apply.out" >&2
		return 1
	fi
	return 0
}

# 1. GPT, EFI system partition, the automatic layout, installboot.
name=gpt-efi
n=$((n + 1))
blank 3000
cat >"$tmp/q" <<EOF
init gpt
create gpt0 size=260M type=efi fs=fat32
create gpt1 size=rest type=openbsd
auto ram=1G fstab=$tmp/fstab.gpt
installboot
EOF
if apply_ok "$tmp/q"; then
	rule7
	bootcode
	sector 1 "$tmp/s1"
	dd if="$tmp/s1" bs=8 count=1 2>/dev/null | grep -q 'EFI PART' ||
	    bad "no GPT header"
	ffs_ok 3
	fstab_ok "$tmp/fstab.gpt"
	efi=$($SU disklabel "$vnd" | awk '$1 ~ /^[a-p]:$/ && $4 == "MSDOS" {
	    sub(":", "", $1); print $1; exit }')
	if [ -z "$efi" ]; then
		bad "the EFI system partition has no letter"
	elif ! $SU mount_msdos -o rdonly "/dev/$vnd$efi" /mnt; then
		bad "mount_msdos of $efi fails"
	else
		for f in BOOTX64.EFI BOOTIA32.EFI; do
			$SU cmp -s "/mnt/efi/BOOT/$f" "/usr/mdec/$f" ||
			    bad "/efi/BOOT/$f is not /usr/mdec/$f"
		done
		$SU umount /mnt
	fi
	grep -q 'installboot -v ' "$tmp/apply.out" ||
	    bad "apply does not say installboot"
	grep -q '^   the superblock shows ffs2$' "$tmp/apply.out" ||
	    bad "apply does not say: the superblock shows ffs2"
	grep -q 'shows a ' "$tmp/apply.out" && bad "apply says: shows a"
fi
detach

# 2. MBR, the automatic layout for large disks, installboot.
name=mbr
n=$((n + 1))
blank 16000
cat >"$tmp/q" <<EOF
init mbr
create mbr3 size=rest type=openbsd active=yes
auto ram=1G fstab=$tmp/fstab.mbr
installboot
EOF
if apply_ok "$tmp/q"; then
	rule7
	bootcode
	ffs_ok 9
	fstab_ok "$tmp/fstab.mbr"
	grep -q ',wxallowed' "$tmp/fstab.mbr" || bad "no wxallowed line"
	start=$($SU fdisk "$vnd" | awk '$1 == "*3:" {
	    b = substr($0, index($0, "[") + 1); sub(/:.*/, "", b); print b + 0 }')
	if [ -z "$start" ]; then
		bad "entry 3 is not active"
	else
		signature "$start"
	fi
	if $SU mount -t ffs -o rdonly "/dev/${vnd}a" /mnt; then
		$SU cmp -s /mnt/boot /usr/mdec/boot ||
		    bad "/boot on a is not /usr/mdec/boot"
		$SU umount /mnt
	else
		bad "mount of a fails"
	fi
fi
detach

# 3. No table: a disklabel from sector 0. installboot is refused: it
# would write biosboot in sector 0, which fdisk(8) reads as an MBR.
name=no-table
n=$((n + 1))
blank 1000
printf 'auto\ninstallboot\n' >"$tmp/q"
if echo "$vnd" | $DT apply "$vnd" "$tmp/q" >"$tmp/apply.out" 2>&1; then
	bad "apply does not refuse installboot"
fi
grep -q 'needs an MBR or a GPT' "$tmp/apply.out" ||
    bad "apply does not say why"
sector 0 "$tmp/s0"
dd if=/dev/zero of="$tmp/z" bs=512 count=1 2>/dev/null
cmp -s "$tmp/s0" "$tmp/z" || bad "apply wrote sector 0"
printf 'auto fstab=%s\n' "$tmp/fstab.none" >"$tmp/q"
if apply_ok "$tmp/q"; then
	rule7
	ffs_ok 1
	fstab_ok "$tmp/fstab.none"
	head -1 "$tmp/show.out" | grep -q ', no table$' ||
	    bad "disktool does not show a disk with no table"
fi
detach

# 4. An MBR over a GPT with no entries: the GPT headers go.
name=gpt-to-mbr
n=$((n + 1))
blank 2000
printf 'init gpt\n' >"$tmp/q"
if apply_ok "$tmp/q"; then
	total=$($SU disklabel "$vnd" | awk '$1 == "total" { print $3 }')
	cat >"$tmp/q" <<EOF
init mbr
create mbr3 size=rest type=openbsd active=yes
auto ram=512M
EOF
	if apply_ok "$tmp/q"; then
		rule7
		bootcode
		head -1 "$tmp/show.out" | grep -q MBR ||
		    bad "disktool does not show an MBR"
		sector 1 "$tmp/s1"
		sector $((total - 1)) "$tmp/sl"
		dd if=/dev/zero of="$tmp/z" bs=512 count=1 2>/dev/null
		cmp -s "$tmp/s1" "$tmp/z" || bad "sector 1 is not clear"
		cmp -s "$tmp/sl" "$tmp/z" || bad "the last sector is not clear"
		ffs_ok 1
	fi
fi
detach

# 5. An fstab file that is there: apply stops before it writes.
name=fstab-there
n=$((n + 1))
blank 2000
echo keep >"$tmp/fstab.there"
sector 0 "$tmp/s0.before"
printf 'init mbr\ncreate mbr3 size=rest type=openbsd\nauto fstab=%s\n' \
    "$tmp/fstab.there" >"$tmp/q"
if echo "$vnd" | $DT apply "$vnd" "$tmp/q" >"$tmp/apply.out" 2>&1; then
	bad "apply does not refuse"
fi
grep -q 'fstab.there' "$tmp/apply.out" || bad "apply does not name the file"
sector 0 "$tmp/s0.after"
cmp -s "$tmp/s0.before" "$tmp/s0.after" || bad "apply wrote sector 0"
[ "$(cat "$tmp/fstab.there")" = keep ] || bad "the file changed"
detach

# 6. The screen: n on a blank disk with the values the form gives (GPT,
# EFI 260M, auto, installboot), then Apply. The screen unveils before the
# checks of Apply run, so access(2) of installboot must work under its
# unveil (gate G3 found "installboot: /usr/sbin/installboot: Permission
# denied" here).
name=screen
if command -v tmux >/dev/null 2>&1; then
	n=$((n + 1))
	blank 3000
	sock=disktool-newdisk-$$
	pane() { tmux -L "$sock" capture-pane -p -t dt -S -200; }
	k() { tmux -L "$sock" send-keys -t dt "$@"; sleep 1; }
	# last: the last line of the pane that is not empty.
	last() { pane | awk 'NF { l = $0 } END { print l }'; }
	tmux -L "$sock" -f /dev/null new-session -d -s dt -x 100 -y 50 \
	    "$DT $vnd; echo exit \$?; sleep 600"
	sleep 2
	# n asks first, data or boot, with no default: b, then enter queues
	# the boot form.
	k n
	k b
	k Enter
	k a
	k y
	k "$vnd" Enter
	i=0
	while [ $i -lt 180 ] && ! last | grep -q 'Press Enter'; do
		sleep 1
		i=$((i + 1))
	done
	pane >"$tmp/screen.out"
	grep -q 'Permission denied' "$tmp/screen.out" &&
	    bad "the screen says Permission denied"
	grep -q 'installboot -v ' "$tmp/screen.out" ||
	    bad "no installboot on the screen"
	k Enter
	pane | grep -q 'applied; backup: ' || bad "the screen says no backup"
	k q
	pane | grep -q '^exit 0$' || bad "the screen does not exit 0"
	tmux -L "$sock" kill-server 2>/dev/null
	[ "$fail" -eq 0 ] || cat "$tmp/screen.out" >&2
	efi=$($SU disklabel "$vnd" | awk '$1 ~ /^[a-p]:$/ && $4 == "MSDOS" {
	    sub(":", "", $1); print $1; exit }')
	if [ -z "$efi" ]; then
		bad "the EFI system partition has no letter"
	elif ! $SU mount_msdos -o rdonly "/dev/$vnd$efi" /mnt; then
		bad "mount_msdos of $efi fails"
	else
		$SU cmp -s /mnt/efi/BOOT/BOOTX64.EFI /usr/mdec/BOOTX64.EFI ||
		    bad "/efi/BOOT/BOOTX64.EFI is not /usr/mdec/BOOTX64.EFI"
		$SU umount /mnt
	fi
	detach
else
	echo "test_newdisk: no tmux(1): the screen is not tested"
fi

tmpdirs >"$tmp/tmpdirs.after"
name=tmp
cmp -s "$tmp/tmpdirs.before" "$tmp/tmpdirs.after" ||
    bad "installboot left a folder in /tmp"

echo "test_newdisk: $n disks, $fail failures"
[ $fail -eq 0 ]
