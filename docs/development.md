# Development

How disktool works, and how it is tested. The manual says how to use it;
[plan.md](plan.md) holds the facts found in each phase and the reasons for
each choice. The text people read follows [writing.md](writing.md).

## Make targets

| Target           | What it does |
|------------------|--------------|
| `make`           | Builds `disktool`. |
| `make test`      | The tests that need no root and write no disk: unit, show, apply -n, the screen and its pictures, licence, fish and documents. |
| `make golden`    | Writes the golden output of show, apply -n and the screen again. Check the diff before a commit. |
| `make screenshots` | Draws the pictures of the screen in `docs/screenshots` again (see below). Look at them before a commit. |
| `make test-root` | The tests that write to vnd(4) disks, as root. In a test VM only. |
| `make install`   | Installs the program, the manual and the fish completions under `PREFIX` (`/usr/local`). |
| `disktool-test`  | The test build (see below). |

disktool is C99, for OpenBSD only, with base curses. `-Werror` is on.

## The sources

| File | What it holds |
|------|---------------|
| `src/disktool.h` | The model of a disk, the queue and the operations, and every function between the files. |
| `src/main.c` | The commands, the options, pledge(2) and unveil(2), and the helper children. |
| `src/io.c` | Opens disks and images; reads and writes sectors; the list of the test build. |
| `src/mbr.c`, `src/gpt.c`, `src/label.c` | Read the MBR (with the kernel's rule for a GPT), the GPT and the disklabel. |
| `src/write.c` | Writes them: MBR, both GPT headers and arrays, the disklabel with its checksum. |
| `src/model.c` | Reads one disk into the model, and checks it: overlaps, stale letters, free space. |
| `src/fsinfo.c` | Reads the superblock of FFS, FAT and ext2: kind, size, space used, label. |
| `src/use.c` | What is in use: mounts (getfsstat), swap (swapctl), softraid (bio). |
| `src/find.c` | `disktool find` and the `L` key: reads the free space or the whole disk for lost filesystems, disklabels and GPTs. No writes. |
| `src/softraid.c` | Reads the softraid metadata of a chunk, and asks the kernel for the volumes. |
| `src/ops.c` | Parses an operation, checks it against the model, changes the model, and gives its steps as text. No I/O. |
| `src/auto.c` | The automatic layout of `disklabel -A`, from `editor.c` of OpenBSD 8.0. |
| `src/exec.c` | Apply: the checks before the first write, the backup, and each step. |
| `src/progress.c` | The progress line of a base tool that Apply runs: what the tool tells of how far it is. No I/O. |
| `src/move.c` | Moves and copies with a journal; resume. |
| `src/view.c` | The notes, the rows and the info of a disk, for show and the screen. |
| `src/show.c` | `disktool show`. |
| `src/tui.c` | The screen: rows, keys, forms, the queue, Apply; tabs for disks that you plug in or unplug. |
| `src/watch.c` | The child that looks at `hw.disknames` every 2 seconds, and the parse of that list. |
| `src/util.c` | Sizes, CRC32, GUIDs, names of types. |

The model is plain data. `ops.c` and `view.c` do no I/O, so the unit
tests can run every rule on a model built in memory.

## The rules

The eight rules of the plan (section 1) hold in all the code:

1. Nothing is written before Apply. Until then, disks are open read-only.
2. Before each operation, Apply reads the tables again. It stops when they
   are not as the queue expects (`dt_tables_equal`).
3. Before its first write, Apply saves the tables (`/var/backups/disktool/`),
   with a `restore.sh` and the command that puts them back. disktool never
   deletes a backup.
4. Nothing in use changes: mounted, swap, a chunk of an attached softraid
   volume, or anything on top of data in use. The checks are in `ops.c`
   (`in_use` and the callers), so `apply -n` and the screen refuse first.
5. A move survives a crash (see [Moves](#moves)).
6. disktool writes the tables itself, and runs the base tools for
   filesystems: newfs, newfs_msdos, newfs_ext2fs, growfs, the fsck
   programs, installboot, bioctl. It never writes a filesystem itself.
7. In the tests, fdisk(8) and disklabel(8) must read what disktool says it
   wrote.
8. Tests never write to a real disk. The test build refuses any disk that is
   not on its list, and always the disk of `/`.

## Apply

`dt_apply_check` runs before the first write: it checks the programs that
the steps need (`needs_tools`), tries each new FFS with `newfs -N` on the
raw disk, checks an fstab file for `auto`, the passfile and terminal for
softraid, and that every other disk that a copy or a softraid volume names
is one that the test build takes.

Then, for each operation: read the disk again (rule 2), write the tables,
run the tools, check each new filesystem with fsck, write the fstab lines.
The MBR and GPT go to the disk with pwrite(2); the disklabel goes through
`DIOCWDINFO` on a real disk, and as its sector in an image. After a table
write, `DIOCRLDINFO` makes the kernel read the tables again, and Apply
reads them back and compares them with what it wrote.

Before a change to `/etc/fstab`, Apply copies the old file into the
backup. Lines name the partition by DUID, as the installer writes them.

## Moves

A move or copy writes the data in pieces of 1M (`dt_move_chunk`). The
journal (`/var/db/disktool/move.journal`, or `IMAGE.disktool/` for an
image) holds the move, then two slots for its state, written in turn, so
that a torn write leaves the state before it. The pieces go from the end
that is never written over data not yet copied. When the move is shorter
than a piece, each piece goes in the journal first ("buffered"). The
tables change after the last piece; then the journal goes. The comment at
the top of `src/move.c` gives the layout of the file.

pledge(2) forbids `DIOCCACHESYNC`, which the journal needs after each
piece. A child started before the pledge (the flusher) sends it, when the
parent asks over a socketpair. A second child answers the bio queries of
softraid in the same way: the kernel kills a pledged process that sends
`BIOCLOCATE`.

`disktool resume` reads the journal: with no action it says where each
part of the data is; `finish` copies the rest, `back` puts the copied
pieces back. While a journal is there, no other command changes that disk.

## The test build

`make disktool-test` builds with `-DDT_TEST`. That build:

- writes only to the disks in `DISKTOOL_TEST_DISKS`, a list with blanks
  between the names (`"vnd0 vnd1"`), and to softraid volumes whose chunks
  are all on them; never to the disk of `/`;
- takes the backup folder, the fstab and the journal from
  `DISKTOOL_BACKUPS`, `DISKTOOL_FSTAB` and `DISKTOOL_JOURNAL`;
- takes the size of a piece from `DISKTOOL_CHUNK` (bytes);
- stops with SIGKILL at a given point of a move (`DISKTOOL_STOP`), and
  waits after each piece (`DISKTOOL_SLOW`), for the crash tests;
- acts as if the bio query failed with `DISKTOOL_BIO=none`.

`DISKTOOL_E2FSPROGS=none` and `DISKTOOL_DOSFSTOOLS=none` work in both
builds: disktool then ignores the e2fsprogs or the dosfstools package.
`DISKTOOL_NEWDUID` gives the DUID of `duid new`, so that the golden output
of `test_ops.sh` and `test_tui.sh` stays the same.

## Tests

`make test`, as any user:

| Test | What it checks |
|------|----------------|
| `tests/test_unit` | The model, the rules of each operation, the steps, the notes, the automatic layout, the journal (also with a stop at each point), softraid. |
| `tests/test_show.sh` | `disktool show` of each image in `tests/images/` against `tests/golden/NAME.out`. `tests/mkimg` makes the images from the `.spec` files. |
| `tests/test_ops.sh` | `disktool apply -n` of each FILE in `tests/ops/` against `tests/golden/ops-NAME.out`. |
| `tests/test_progress.sh` | The progress line: a slow script in place of a tool, to a file and under script(1). |
| `tests/test_tui.sh` | The screen, in tmux(1): keys in, each screen against `tests/golden/tui-NAME.txt`. |
| `tests/test_screenshots.sh` | The pictures in `docs/screenshots` against new ones from `tools/screenshots.sh`, byte for byte. Skipped with no tmux(1) or newfs_ext2fs(8). |
| `tests/test_fish.sh` | `disktool.fish` against the options of the program, and its completions in fish, when fish is installed. |
| `tests/test_docs.sh` | The README and the manual against the code and [writing.md](writing.md). |
| `tests/test_licence.sh` | The ISC notice in each source file. |

A change to what show, apply -n or the screen print changes the golden
files: run `make golden`, and read `git diff tests/golden` before the
commit.

A change to the screen also changes the pictures in the README. Run `make
screenshots`. `tools/screenshots.sh` makes two disk images with made-up
partitions, runs the screen on them in tmux(1) at 80 x 24, and sends keys.
`tools/screen_svg.awk` draws each screen (`tmux capture-pane -e`) as an
SVG picture of a terminal window. Line drawing becomes lines on the grid
of the cells, and each word of text has the width of its cells. So the
columns stay in line in any monospace font. The same screen always gives
the same bytes. The images need about 700M in `TMPDIR`.

`make test-root` needs root (doas) and vnd(4), and runs the base tools.
Run it in a test VM only, with `DISKTOOL_ROOT_TESTS=yes`, and one root test
at a time on a VM. The tests use vnd devices on files in `/tmp`, or a
spare disk of the VM that they name; never the disk of `/`.

| Test | What it checks |
|------|----------------|
| `tests/root/test_backends.sh` | The disk read through the kernel against the same disk read as an image; fdisk and disklabel against disktool; mounts show as in use. |
| `tests/root/test_apply.sh` | Apply and restore; refusals when the disk changes after the question. |
| `tests/root/test_resize.sh` | Resize of each filesystem; disks that grow. |
| `tests/root/test_fat.sh` | FAT16 and FAT32 of many sizes. |
| `tests/root/test_move.sh` | Move and copy of each filesystem, stops and resume. |
| `tests/root/test_crash.sh` | 400 moves stopped by SIGKILL, then resume; the data stays the same. |
| `tests/root/test_random.sh` | Random queues (`-n`, `-s SEED`, `-k DIR`), each checked against the base tools and restored. |
| `tests/root/test_auto.sh` | The automatic layout against `disklabel -A` on disks of many sizes. |
| `tests/root/test_newdisk.sh` | A new disk in one step: boot code, layout, fstab file, installboot. |
| `tests/root/test_softraid.sh` | RAID 1 and CRYPTO volumes, attach and detach, refusals. |
| `tests/root/test_relabel.sh` | Relabel of FAT16, FAT32 and ext2 with files; restore; refusals. |
| `tests/root/test_duid.sh` | A new DUID: disklabel, `hw.disknames` and fstab; restore; refusals. |
| `tests/root/test_mount.sh` | Mount and unmount from the screen, in tmux(1): busy, read-only, swap. |
| `tests/root/test_uuid.sh` | A new UUID for ext2 of newfs_ext2fs and of mke2fs, and a new volume ID for FAT16 and FAT32, with files: each copy of the superblock; restore and restore.sh; refusals. |
| `tests/root/test_area.sh` | Moves of the OpenBSD partition with an FFS2, an ext2 and a FAT16 with files: up with installboot, down with the data for the old label sector from the journal, stops and resume, a GPT, and random stopped moves. |
| `tests/root/test_logical.sh` | Logical MBR entries: with no disklabel, the kernel letter of the first one and the refusal for the next; with a disklabel, FAT16 and ext2 with files, a delete that renumbers, and moves over the entry's own extended boot record, stopped at each point. |
| `tests/root/test_find.sh` | Find and recover an FFS2, an ext2 and a FAT16 that were deleted, with files: the same sums, and the checks pass; a find that is gone stops Apply. |
| `tests/root/test_hotplug.sh` | Disks plugged in and unplugged under the screen, in tmux(1): new tabs, unplugged queues, the same disk and a different disk back. |

Each bug that is fixed gets a test that fails without the fix.

## A new operation

1. Add it to `opnames` in `src/ops.c`, with its keys.
2. Parse its keys in `dt_op_parse`, and check them in `op_NAME`.
3. Give its steps in `dt_op_steps`, and run them in `src/exec.c`.
4. Give its form and key in `src/tui.c`, and its notes in `src/view.c`.
5. Add it to the manual and to the README's table of operations.
6. Add unit checks, a FILE in `tests/ops/`, and a root test.

`tests/test_docs.sh` fails until the manual and the README name it.
