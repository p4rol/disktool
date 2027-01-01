# disktool

disktool is a full-screen partition manager for OpenBSD. It runs in a
terminal or on the serial console.

You see the MBR or GPT and the disklabel of a disk on one screen. You put
operations in a queue, and the screen shows the disk after the queue.
Nothing is written to the disk until you apply the queue.

disktool works with the filesystems that OpenBSD can make: FFS, FAT, ext2
and swap. It can create, delete, format, check, resize, move and copy
partitions. It can also make a new disk that boots, and softraid volumes.
It gives a FAT or ext2 filesystem a new label, and a disk a new DUID. From
the screen, it mounts and unmounts filesystems, and turns swap on and off.

## Status

Version 1.0.0 does all that the [plan](docs/plan.md) gives for 1.0.0. It
passed a trial on a USB stick and on a VM disk (gate G3).

Version 1.1.0 adds Phase 10 of the plan: refresh, a progress line,
relabel, a new DUID, and mount and unmount from the screen. A new disk
asks first if it is for data or to boot.

Version 1.6.0 adds Phases 11 to 15 of the plan. A plugged-in disk gets
its own tab, and `uuid` gives a new UUID or volume ID. `find` and
`recover` bring back lost partitions. The OpenBSD partition moves with
its disklabel, and an MBR can hold extended and logical entries.

## Install

On OpenBSD 8.0:

1. Run `make`.
2. Run `doas make install`.

This installs `/usr/local/sbin/disktool`, the manual `disktool(8)` and the
completions for the fish shell.

disktool is tested on OpenBSD 8.0 (amd64).

## Commands

| Command | What it does |
|---------|--------------|
| `disktool [disk ...]` | Opens the screen. With no disk, it shows all disks. |
| `show` | Prints the disks as text. |
| `apply` | Reads a FILE of operations, prints the steps, and runs them after you type the name of the disk. With `-n`, it only prints them. |
| `restore` | Puts back the tables that Apply saved. |
| `resume` | Finishes a move that was stopped, or puts it back. |
| `find` | Looks for lost partitions in the free space, or on the whole disk with `-a`, and prints the lines that bring them back. It writes nothing. |

Run disktool as root to read and write real disks. With `-f`, disktool
reads a disk image, a file that holds a whole disk. On an image, Apply
writes the tables only.

On a terminal, a progress line shows when a base tool runs for more than
2 seconds. It gives the time, and how far the tool is when it says so.

## The screen

A bar shows the disk from start to end, and a table shows its partitions.
The keys:

| Key | What it does |
|-----|--------------|
| `n` | A new partition; on a blank disk, a new disk in one step, for data or to boot. |
| `d`, `f`, `c` | Delete, format, check. |
| `r`, `v`, `y` | Resize, move, copy. |
| `t`, `m`, `s` | Type and flags, mount point, softraid. On the disk row, `t` gives a new DUID. |
| `L` | Find lost partitions. Enter on a find puts `recover` in the queue. |
| `e` | A new label for a FAT or ext2 filesystem, and a new UUID or volume ID. |
| `o` | Mount or unmount now, or swap on or off. Only when the queue of the disk is empty. |
| `u`, `p` | Undo; the disk as it is now. |
| `ctrl-r` | Read the disks again. Each queue is checked again. |
| `a` | The steps of the queue. Press `y` there to apply them. |
| `w` | Save the queue in a FILE. |
| `?`, `q` | Help, quit. |

A disk that you plug in gets its own tab, and a box tells you what disk it
is. Nothing is written to it.

### Pictures of the screen

The disks in these pictures are disk images. A disk of 2G with GPT: an
EFI partition, a Linux partition and the OpenBSD partition.

![The bar and the table of a disk](docs/screenshots/overview.svg)

Enter shows all that disktool knows about a partition:

![The entry of the EFI partition](docs/screenshots/info.svg)

`n` on free space in the disklabel opens the form for a new partition:

![The form for a new disklabel partition](docs/screenshots/new.svg)

`a` shows the steps of the queue, before you apply it:

![The steps of the queue](docs/screenshots/steps.svg)

`n` on a blank disk makes a new disk in one step. It asks first what the
disk is for: data (one FFS partition) or boot. This is the form for a boot
disk:

![The form for a new disk](docs/screenshots/newdisk.svg)

The screen shows the new disk before Apply writes it. The layout is the
one that the installer makes for a disk of 32G and 8G of RAM:

![The new disk in the queue](docs/screenshots/newdisk-queued.svg)

## Operations

A FILE holds one operation on each line, as the screen makes them:

    create b size=4G fstype=swap
    create d size=rest fs=ffs2 mount=/srv

| Operation | What it does |
|-----------|--------------|
| `init` | A new GPT or MBR on a disk with no table; `init none` deletes a table with no entries. |
| `create` | A new partition, with a new filesystem. In an MBR, also the extended entry, and logical entries (`mbr4` and up) in it. |
| `delete` | Deletes a partition. |
| `type` | A new type or fstype. |
| `flags` | New flags of an entry: active, name, bootable. |
| `mount` | The mount point, in `/etc/fstab`. |
| `format` | A new filesystem. |
| `duid` | A new DUID for the disk, at random or typed; the lines of `/etc/fstab` follow it. |
| `relabel` | A new label for a FAT or ext2 filesystem, with no format (with `fatlabel` or `e2label` from the ports). |
| `uuid` | A new UUID for an ext2, or a new volume ID for a FAT (with `tune2fs` or `mlabel` from the ports). |
| `recover` | An entry or a letter at the place of a lost filesystem or disklabel, with no format, as `find` gives it. |
| `check` | Checks the filesystem, and repairs it if you ask. |
| `resize` | A new size; the start stays. |
| `gpt-fix-end` | Moves the backup GPT to the end of a disk that has grown. |
| `area` | The OpenBSD area of the disklabel. |
| `move` | A new start, with the data. The OpenBSD partition moves with its disklabel and its letters. |
| `copy` | A new partition with the data of another one, on this disk or another disk. |
| `auto` | The installer's automatic layout, with an FFS on each partition. |
| `installboot` | Makes the disk boot. |
| `softraid` | A new softraid volume: RAID 1 or CRYPTO. |
| `attach` | Attaches the softraid volume of a chunk again. |
| `detach` | Detaches the softraid volume of a chunk. |

The manual, `disktool(8)`, gives the keys of each operation.

## What each filesystem can do

| Filesystem | Make | Check | Grow | Make smaller | Move and copy |
|------------|------|-------|------|--------------|---------------|
| FFS        | yes  | yes   | yes  | no           | yes           |
| FAT        | yes  | yes   | no   | no           | yes           |
| ext2       | yes  | yes   | yes  | yes          | yes           |
| swap       | yes  |       | yes  | yes          | yes           |

To check ext2, disktool uses e2fsck when the e2fsprogs package is
installed. Without it, disktool uses fsck_ext2fs from base, which stops on
many ext2 sizes. To resize ext2, disktool needs e2fsprogs.

## Safety

- disktool changes nothing in use: a mounted filesystem, active swap, or a
  chunk of an attached softraid volume.
- Mount, unmount and swap (`o`) run at once, but only when the queue of
  the disk is empty. disktool never unmounts `/`, `/usr` or `/var`.
- Before its first write, Apply saves the tables in
  `/var/backups/disktool/`. `disktool restore` puts them back.
- Before each operation, Apply reads the disk again. It stops if the disk
  is not as the queue expects.
- A move keeps a journal. After a power cut, `disktool resume` finishes the
  move or puts it back.

## Examples

Use all of a VM disk that has grown:

    gpt-fix-end
    resize gpt1 size=rest
    resize k size=rest

Make a new disk that boots by UEFI, with the installer's layout:

    init gpt
    create gpt0 size=260M type=efi fs=fat32
    create gpt1 size=rest type=openbsd
    auto fstab=/tmp/fstab.new
    installboot

Make a RAID 1 volume of `a` on this disk and `a` on sd2:

    softraid a level=raid1 with=sd2:a

The new volume is a disk of its own, with its own partitions.

## Build and test

`make test` needs no root and writes no disk. It needs tmux(1), which is
in base, for the tests of the screen.

    make
    make test

The tests that write to disks need root. Run them in a test VM only, as
[development.md](docs/development.md) says.

## Documents

- The manual: `disktool(8)`, from [disktool.8](disktool.8).
- [docs/development.md](docs/development.md): how disktool works, and its
  tests.
- [docs/plan.md](docs/plan.md): the plan, the facts found, and each choice.
- [docs/writing.md](docs/writing.md): the rules for the text people read.

## Bugs

Report bugs in [GitHub Issues](https://github.com/p4rol/disktool/issues).
Report a vulnerability privately, as [SECURITY.md](SECURITY.md) describes.

## Licence

ISC. See [LICENSE](LICENSE).
