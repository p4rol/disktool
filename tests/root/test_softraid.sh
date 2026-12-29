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
# test_softraid.sh: softraid volumes (plan, Phase 8), with the test build,
# on two vnd(4) disks:
#   1. a RAID 1 volume of a chunk on each disk; bioctl(8) shows what
#      disktool shows; the volume is a disk that the test build takes
#      (rule 8), with an FFS made by disktool;
#   2. a chunk in use cannot be deleted, and a volume with a mounted
#      filesystem is not detached (S8c);
#   3. detach, then attach: the volume comes back, with its files;
#   4. CRYPTO with a passphrase file, over the metadata of the RAID 1; a
#      wrong passphrase attaches nothing; a passphrase file that others
#      can read is refused before any write;
#   5. a RAID 1 of chunks with the metadata of two other volumes, which
#      bioctl -C force alone refuses (S8d): disktool clears it first;
#   6. CRYPTO with no passphrase file and no terminal is refused before
#      any write (when the test runs with no terminal).
#
# Needs root (doas) and changes nothing but two vnd devices, the volumes
# made of them, /mnt and files in its own temporary folder. Run it only in
# the test VM (plan D7), with DISKTOOL_ROOT_TESTS=yes.
set -u
cd "$(dirname "$0")/../.." || exit 1
SU=${SU:-doas -n}

if [ "${DISKTOOL_ROOT_TESTS:-}" != yes ]; then
	echo "test_softraid: set DISKTOOL_ROOT_TESTS=yes, in the test VM only" >&2
	exit 1
fi
v0=${VND:-vnd0}
v1=${VND2:-vnd1}
for v in "$v0" "$v1"; do
	case $v in
	vnd[0-9]) ;;
	*)	echo "test_softraid: $v is not a vnd device" >&2; exit 1 ;;
	esac
	if $SU vnconfig -l 2>/dev/null | grep -q "^$v: covering"; then
		echo "test_softraid: $v is in use" >&2
		exit 1
	fi
done

tmp=$(mktemp -d /tmp/disktool-softraid.XXXXXXXXXX) || exit 1

# vol: the volume that has chunk ${v0}a, or nothing.
vol() {
	$SU bioctl softraid0 2>/dev/null | awk -v c="<${v0}a>" '
	    $1 == "softraid0" { v = $5 } $NF == c { print v; exit }'
}
detach_vol() {
	V=$(vol)
	[ -n "$V" ] && $SU bioctl -d "$V"
}
cleanup() {
	$SU umount /mnt 2>/dev/null
	detach_vol
	$SU vnconfig -u "$v0" 2>/dev/null
	$SU vnconfig -u "$v1" 2>/dev/null
	$SU rm -rf "$tmp"
}
trap cleanup 0
trap 'exit 1' 1 2 15

DT="$SU env DISKTOOL_TEST_DISKS=\"$v0 $v1\" DISKTOOL_BACKUPS=$tmp/backups \
DISKTOOL_FSTAB=$tmp/fstab ./disktool-test"
echo '# the test fstab' >"$tmp/fstab"

fail=0
n=0
bad() {
	echo "FAIL $name: $*" >&2
	fail=$((fail + 1))
}

# apply DISK LINE...: the lines as a FILE, applied to DISK.
apply() {
	disk=$1
	shift
	printf '%s\n' "$@" >"$tmp/q"
	echo "$disk" | eval "$DT apply $disk $tmp/q" >"$tmp/apply.out" 2>&1
}
# plan DISK LINE...: apply -n, for the refusals of the queue.
plan() {
	disk=$1
	shift
	printf '%s\n' "$@" >"$tmp/q"
	eval "$DT apply -n $disk $tmp/q" >"$tmp/apply.out" 2>&1
}
said() {
	grep -q -- "$1" "$tmp/apply.out" || { bad "no \"$1\""
		tail -4 "$tmp/apply.out" >&2; }
}
# shows DISK TEXT: disktool show DISK has TEXT.
shows() {
	$SU ./disktool show "$1" >"$tmp/show.out" 2>&1
	grep -q -- "$2" "$tmp/show.out" || { bad "show $1 has no \"$2\""
		cat "$tmp/show.out" >&2; }
}

# Two disks of 64M, each with one RAID partition a.
for v in "$v0" "$v1"; do
	dd if=/dev/zero of="$tmp/$v.img" bs=1m count=0 seek=64 2>/dev/null
	$SU vnconfig "$v" "$tmp/$v.img" || exit 1
	apply "$v" 'init mbr' 'create mbr3 size=rest type=openbsd' \
	    'create a size=rest fstype=RAID' || { cat "$tmp/apply.out" >&2
		exit 1; }
done
name=blank
shows "$v0" "no softraid metadata"

# 1. RAID 1.
name=raid1
n=$((n + 1))
apply "$v0" "softraid a level=raid1 with=$v1:a" ||
    { bad "apply fails"; tail -5 "$tmp/apply.out" >&2; }
V=$(vol)
if [ -z "$V" ]; then
	bad "bioctl shows no volume"
else
	said "the volume: $V, a disk of 128496 sectors (RAID 1, online)"
	$SU bioctl softraid0 | grep -q "<${v1}a>" || bad "bioctl: no ${v1}a"
	shows "$v0" "in use: softraid RAID 1 $V, chunk 1 of 2"
	shows "$v1" "in use: softraid RAID 1 $V, chunk 2 of 2"
	shows "$V" "softraid RAID 1 volume, online: chunks ${v0}a, ${v1}a"
	apply "$V" 'init mbr' 'create mbr3 size=rest type=openbsd' \
	    'create a size=rest fs=ffs2' ||
	    { bad "the volume cannot be written"; tail -5 "$tmp/apply.out" >&2; }
	$SU fsck_ffs -n "/dev/r${V}a" >/dev/null 2>&1 ||
	    bad "fsck_ffs -n fails on ${V}a"
	$SU mount "/dev/${V}a" /mnt && $SU cp /etc/rc /mnt/rc &&
	    $SU umount /mnt || bad "${V}a cannot be mounted and written"
fi

# 2. What is in use stays.
name=in-use
n=$((n + 1))
plan "$v0" 'delete a' && bad "delete of an attached chunk passes"
said "a is a softraid chunk"
$SU mount "/dev/${V}a" /mnt || bad "${V}a cannot be mounted"
plan "$v0" 'detach a' && bad "detach passes with ${V}a mounted"
said "is in use (${V}a is mounted on /mnt)"
[ "$(vol)" = "$V" ] || bad "the volume is gone"
$SU umount /mnt

# 3. Detach and attach again.
name=detach-attach
n=$((n + 1))
apply "$v0" 'detach a' || { bad "detach fails"; tail -3 "$tmp/apply.out" >&2; }
[ -z "$(vol)" ] || bad "the volume is still there"
shows "$v0" "softraid RAID 1, chunk 1 of 2, not attached"
apply "$v0" "attach a with=$v1:a" ||
    { bad "attach fails"; tail -3 "$tmp/apply.out" >&2; }
V=$(vol)
if [ -z "$V" ]; then
	bad "attach made no volume"
else
	$SU mount -r "/dev/${V}a" /mnt && cmp -s /etc/rc /mnt/rc ||
	    bad "the file is not on the volume after attach"
	$SU umount /mnt 2>/dev/null
	apply "$v0" 'detach a' || bad "detach fails"
fi

# 4. CRYPTO with a passphrase file, over the metadata of the RAID 1.
name=crypto
n=$((n + 1))
printf '%s\n' 'disktool test 1' | $SU dd of="$tmp/pass" 2>/dev/null
$SU chmod 600 "$tmp/pass"
printf '%s\n' 'disktool test 2' | $SU dd of="$tmp/wrong" 2>/dev/null
$SU chmod 600 "$tmp/wrong"
printf '%s\n' 'disktool test 1' | $SU dd of="$tmp/open" 2>/dev/null
$SU chmod 644 "$tmp/open"
plan "$v0" "softraid a level=crypto passfile=$tmp/pass" || bad "plan fails"
said "clear the old softraid metadata of ${v0}a (RAID 1, chunk 1 of 2)"
printf '%s\n' "softraid a level=crypto passfile=$tmp/open" >"$tmp/q"
echo "$v0" | eval "$DT apply $v0 $tmp/q" >"$tmp/apply.out" 2>&1 &&
    bad "a passphrase file that others can read passes"
said "must be a file owned by root, with no access for group and others"
grep -q "backup:" "$tmp/apply.out" && bad "it wrote before the refusal"
apply "$v0" "softraid a level=crypto passfile=$tmp/pass" ||
    { bad "apply fails"; tail -5 "$tmp/apply.out" >&2; }
said "cleared the old softraid metadata of ${v0}a"
V=$(vol)
if [ -z "$V" ]; then
	bad "no CRYPTO volume"
else
	shows "$V" "softraid CRYPTO volume, online: chunk ${v0}a"
	apply "$V" 'init mbr' 'create mbr3 size=rest type=openbsd' \
	    'create a size=rest fs=ffs2' || bad "the volume cannot be written"
	apply "$v0" 'detach a' || bad "detach fails"
	apply "$v0" "attach a passfile=$tmp/wrong" &&
	    bad "attach with a wrong passphrase passes"
	said "incorrect key or passphrase"
	[ -z "$(vol)" ] || bad "a wrong passphrase attached the volume"
	apply "$v0" "attach a passfile=$tmp/pass" || bad "attach fails"
	V=$(vol)
	[ -n "$V" ] && $SU fsck_ffs -n "/dev/r${V}a" >/dev/null 2>&1 ||
	    bad "the FFS on the CRYPTO volume is not there after attach"
	detach_vol
fi

# 5. Old metadata of two volumes: CRYPTO on v0a, RAID 1 on v1a (S8d).
name=old-metadata
n=$((n + 1))
shows "$v1" "softraid RAID 1, chunk 2 of 2, not attached"
apply "$v0" "softraid a level=raid1 with=$v1:a" ||
    { bad "apply fails"; tail -5 "$tmp/apply.out" >&2; }
said "cleared the old softraid metadata of ${v0}a"
said "cleared the old softraid metadata of ${v1}a"
[ -n "$(vol)" ] || bad "no volume"
detach_vol

# 6. CRYPTO with no passphrase file and no terminal.
name=no-terminal
if (exec </dev/tty) 2>/dev/null; then
	echo "test_softraid: this run has a terminal: no-terminal is not tested"
else
	n=$((n + 1))
	apply "$v1" 'softraid a level=crypto' &&
	    bad "CRYPTO with no terminal passes"
	said "there is no terminal for bioctl to ask for the passphrase on"
	grep -q "backup:" "$tmp/apply.out" && bad "it wrote before the refusal"
fi

if [ "$fail" -ne 0 ]; then
	echo "test_softraid: $fail failures in $n tests" >&2
	exit 1
fi
echo "test_softraid: $n tests passed"
