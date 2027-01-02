# disktool: plan for a TUI partition manager for OpenBSD

Status, 2026-12-25: decisions taken. The user took every recommendation of
section 12 on 2026-12-25 (D1-D15). No code yet, and no repository. The facts
in section 2 were read on an OpenBSD 8.0 amd64 host on 2026-12-25, read-only.
On the same day the user changed D7: root tests run in a VM on a separate
hypervisor host. Phase 0 ran the same day: spikes S0 to S3 passed, and
the user accepted the S2 screens, so gate G0 passed (section 9, Phase 0
results). Next: Phase 1.

## 1. Goal and rules

A full-screen partition manager for OpenBSD, run from a terminal or the serial
console. It does what GParted does, for the filesystems that OpenBSD itself
can create and use: FFS (FFS1, FFS2), FAT (msdos), ext2 and swap.

You see the disk the way OpenBSD has it, as two levels on one screen: the MBR
or GPT, and the disklabel partitions `a` to `p` inside the OpenBSD partition.
You queue operations, look at the result before anything is written, and then
apply them.

The rules:

1. **Nothing is written before Apply.** Every operation goes into a queue. The
   screen shows the layout as it will be after the queue. Until Apply, the
   tool opens disks read-only.
2. **Every write is checked against the disk as it is now.** Before each
   operation, disktool reads the tables again and checks that they still
   match what the queue expects. A difference stops the queue.
3. **A backup before every write.** Before Apply changes a disk, disktool
   saves its MBR, GPT and disklabel to `/var/backups/disktool/`, and prints
   the command that puts them back. disktool never deletes these backups.
4. **No change to what is in use.** A mounted partition, active swap, or a
   chunk of an attached softraid volume cannot be deleted, moved, shrunk or
   formatted. The kernel
   already refuses some of this (section 2); disktool refuses all of it,
   before Apply.
5. **A move survives a crash.** A move or copy of data keeps a journal. After
   a power cut, disktool finishes the move or puts it back. It never leaves a
   partition half-moved without saying so.
6. **Base tools for filesystems, own code for tables.** disktool reads and
   writes the MBR, GPT and disklabel itself. It runs `newfs`, `growfs`, the
   `fsck` programs and the other base tools for filesystems. It never
   reimplements a filesystem (D5).
7. **Base tools are the reference in tests.** After every write in a test,
   `fdisk` and `disklabel` must read back what disktool says it wrote.
8. **Tests never write to a real disk.** Write tests use image files and
   vnd(4) devices only, and root tests run in a test VM on a separate host
   (D7). The test build refuses any disk that is not on a list the test
   harness gives it.

## 2. Facts checked

On an OpenBSD 8.0 amd64 host (clang 22.1.6), 2026-12-25, read-only:

- **The two levels.** The MBR (or GPT) has one OpenBSD partition: type `A6`,
  or GPT type `824CC7A0-36A8-11E3-890A-952519AD3F61`. The disklabel is in that
  partition. It holds 16 partitions (`MAXPARTITIONS16`), `a` to `p`. Their
  offsets count from the start of the disk, not from the start of the OpenBSD
  partition. `boundstart` and `boundend` mark the area that OpenBSD may use.
- **Headers in base** give every structure: `struct dos_mbr`,
  `struct dos_partition`, `struct gpt_header`, `struct gpt_partition`,
  `GPTSIGNATURE`, `GPT_UUID_OPENBSD`, `GPT_UUID_EFI_SYSTEM`,
  `GPTPARTATTR_BOOTABLE` and `struct disklabel`, all in
  `<sys/disklabel.h>`. `<curses.h>` and `<util.h>` (`opendev(3)`, which takes
  DUIDs) are in base.
- **The ioctls** (`<sys/dkio.h>`): `DIOCGDINFO` (get the label),
  `DIOCGPDINFO` (get the label the disk itself has), `DIOCWDINFO` (set the
  label and write it), `DIOCSDINFO` (set it in the kernel only),
  `DIOCRLDINFO` (read the label again), `DIOCGPART`, `DIOCCACHESYNC`.
- **The kernel's own checks** (`setdisklabel()` in `kern/subr_disk.c`, from
  the 8.0 kernel source):
  - it refuses (`EBUSY`) to move an open partition, or to make it smaller;
  - it lets an open partition grow;
  - it always resets `c` to the whole disk;
  - it makes a new DUID if the label has none;
  - it does **not** check that the label stays inside the OpenBSD partition
    ("XXX missing check if other dos partitions will be overwritten").
    disktool must check this itself.
- **Filesystem types in the label**: `FS_UNUSED` 0, `FS_SWAP` 1,
  `FS_BSDFFS` 7, `FS_MSDOS` 8, `FS_EXT2FS` 17, `FS_RAID` 19 (softraid),
  `FS_NTFS` 20.
- **Base tools and what they can do:**

  | Tool | Use in disktool | Notes |
  |---|---|---|
  | `newfs` | create FFS | `-O 1|2`, `-N` prints and does not write |
  | `growfs` | grow FFS | unmounted only; grows only; `-N`; `-y` skips its question |
  | `tunefs` | no | it has no volume label option |
  | `newfs_msdos` | create FAT | `-L label`, `-F 12|16|32`, `-N` |
  | `newfs_ext2fs` | create ext2 | `-v volname`, `-N`, `-F` for an image file |
  | `fsck_ffs`, `fsck_msdos`, `fsck_ext2fs` | check | `-n` reads only |
  | `makefs` | test images | builds FFS and FAT images with no root |
  | `dumpfs` | details of FFS | |
  | `installboot` | make a disk bootable | Phase 7 |
  | `bioctl` | make, attach and detach softraid volumes | Phase 8; disktool reads the metadata itself |

- **Optional ports**, in the 8.0 package repository: `e2fsprogs` 1.47.3 has
  `resize2fs` (grow and shrink ext2), `e2label` and `tune2fs`;
  `dosfstools` 4.1 has `fatlabel` but no FAT resize. No port can resize FAT,
  and no tool in OpenBSD's base or ports can shrink FFS (NetBSD's
  `resize_ffs` can, but it is not ported). Spike S1 found that these ports work
  only on the **block** device (`/dev/sd2e`), not the raw one (section 9,
  Phase 0 results).
- **vnd(4)** devices exist (`/dev/vnd0c`), but `vnconfig` needs root.
- **The source of `fdisk` and `disklabel`** is not in a standard install.
  We read it from the signed `src.tar.gz` of 8.0. Its ISC
  licence lets us reuse code, with the copyright notices.
- **A real case to handle: a filesystem on `c`.** One host seen has a
  filesystem mounted from `sd0c`, the whole-disk partition, with fstype
  4.2BSD. The label still has stale partitions `a` to `k` from an earlier
  install, and they overlap all of that filesystem. A `newfs` of `sd0k`
  would destroy it. disktool must show this case clearly: `c` in use, and
  `a` to `k` marked as overlapping data that is in use. It must refuse any
  change to `a` to `k` until they are deleted.

Facts proved in spike S0, 2026-12-25 (section 9, Phase 0 results):

- the label is in sector 1 of the OpenBSD partition, byte 0, for MBR and
  for GPT (`d_magic` at byte 0, `d_magic2` at byte 132);
- `DIOCGPDINFO` reads the MBR or GPT again at each call: it returns `c` and
  the spoofed letters only, with no reload. `DIOCRLDINFO` works while a
  partition of the disk is mounted;
- the kernel "spoofs" partitions: it adds non-OpenBSD MBR and GPT
  partitions (for example an EFI FAT partition) to the label it returns, as
  extra letters (`i` and up). `disklabel` then **saves** them in the on-disk
  label. After the MBR entry is removed, the saved letter stays in the label.
  So disktool keeps spoofed letters as `disklabel` does, marks a letter that
  matches an MBR or GPT entry as belonging to it, and marks a saved letter
  with no MBR or GPT entry as stale;
- pledge `stdio rpath disklabel` allows `DIOCGDINFO` and `DIOCGPDINFO`;
  `stdio rpath wpath disklabel` allows `DIOCWDINFO` and `DIOCRLDINFO`;
- the kernel accepts a new partition that overlaps a mounted one. Only
  disktool's own check stops it.

Facts found in Phase 1, 2026-12-25 (section 9, Phase 1 results):

- the kernel uses the GPT only when the MBR is a plain protective MBR
  (`gpt_chk_mbr` in `subr_disk.c`): exactly one entry is in use, its type is
  `EE`, it starts at sector 1, and its size is at most the disk size less 1,
  or `0xFFFFFFFF`. In all other cases, a hybrid MBR included, the kernel
  reads the MBR and ignores the GPT. disktool uses the same rule;
- `makefs -t ffs` puts the FFS2 superblock at byte 8192, not at 65536 as
  `newfs` does. The kernel and `fsck_ffs` look at 65536, 8192 and 262144,
  and disktool looks at the same places;
- `fdisk` prints each EBR as a table of its own, after the MBR. Entry 0 of
  each EBR is the logical partition, with its start counted from the start
  of the disk.

## 3. Scope

### 3.1 In scope

| Operation | FFS | FAT | ext2 | swap |
|---|---|---|---|---|
| Show (size, used, free, mount point, flags) | yes | yes | yes | yes |
| Create | `newfs` | `newfs_msdos` | `newfs_ext2fs` | label only |
| Delete | yes | yes | yes | yes |
| Check | `fsck_ffs` | `fsck_msdos` | `fsck_ext2fs` | no |
| Grow | `growfs` | no | `resize2fs` (port) | label only |
| Shrink | no | no | `resize2fs` (port) | label only |
| Move | block copy | block copy | block copy | label only |
| Copy to free space or another disk | block copy | block copy | block copy | no |
| Volume label | no | `fatlabel` (port, block device), or at create | `e2label` (port, block device), or at create | no |

Also:

- **Tables:** make a new MBR or GPT; add, delete and change MBR and GPT
  entries (type, active flag, GPT attributes and names); add, delete and
  change disklabel partitions (letter, offset, size, fstype, mount point).
- **The OpenBSD area:** set `boundstart` and `boundend`; after a disk gets
  bigger (a VM disk, a cloned disk), move the backup GPT to the new end,
  make the OpenBSD partition bigger, and grow the last partition. This is a
  common job for virtual machines.
- **Automatic layout:** the installer's layout (as `disklabel -A`), then
  edit it.
- **fstab:** show mount points from `/etc/fstab`; write new `fstab` lines by
  DUID for new partitions, on request, with a backup.
- **A new disk in one step** (Phase 7): GPT or MBR, an optional EFI system
  partition with FAT, the OpenBSD partition, the automatic layout, `newfs` of
  each partition, and optionally `installboot`.
- **Non-interactive use:** `disktool show`, `disktool apply FILE` and `-n`
  (print what would happen), for scripts and for tests (section 6).

### 3.2 Out of scope

- Shrinking FFS (D3). There is no tool for it, and writing one is months of
  work with a high risk of lost data.
- Resizing FAT. Moving a FAT partition is in scope.
- NTFS, exFAT, ext3 and ext4 as filesystems that disktool creates. disktool
  shows them, can delete them, and can move them as blocks.
- LVM, LUKS and other systems' volume managers.
- Moving the OpenBSD MBR or GPT partition itself, with all its disklabel
  partitions inside, until Phase 6 has passed gate G2 (D6). Every disklabel
  offset is counted from the start of the disk, so such a move rewrites all
  of them.
- Mouse input (D12).

## 4. Design

### 4.1 Language and platform

C99 with base curses and no other libraries (D2). OpenBSD only: the tool
uses OpenBSD's ioctls and label format. amd64 first; arm64 must build and
pass the tests that use images (D11). Sector sizes of 512 and 4096 bytes.

pledge(2) and unveil(2):

- while it only reads: `stdio rpath tty` and the disk promise, with unveil
  of `/dev`, `/etc/fstab` and nothing else;
- for Apply: also `wpath cpath proc exec`, with unveil of `/sbin`,
  `/usr/sbin`, e2fsck and resize2fs (from the optional port, only when it
  is installed), `/var/backups/disktool` and `/var/db/disktool`.

### 4.2 Layers

```
  tui.c ------------------+          cli.c (show, apply, -n)
                          |            |
                          v            v
              ops.c: queue, check, preview (pure, no I/O)
                          |
                          v
              model.c: disk -> table -> partitions (pure)
                ^                          |
                |                          v
     read side: mbr.c gpt.c label.c    exec.c: write, run tools,
     fsinfo.c (superblocks)            backups, journal (move.c)
                ^                          |
                +---- backend: dev.c (ioctls, root)
                               img.c (image file, no root)
```

- **model.c** holds one disk: its size, sector size, DUID, the outer table
  (none, MBR or GPT), the disklabel, and for each partition its type,
  filesystem, use (mounted, swap, softraid chunk, spoofed) and space used.
  It has no I/O, so every rule can be tested on its own.
- **ops.c** takes a model and an operation, checks it, and returns a new
  model. A queue is a list of operations; the preview is the model after the
  last one. Each operation also lists the steps Apply will run, as text. This
  text is what `-n` prints.
- **The backend** reads and writes sectors and labels. `dev.c` uses
  `opendev(3)` and the ioctls on a real disk or vnd. `img.c` reads and
  writes the same structures in a plain file, so most tests need no root.
  The image backend parses the on-disk label itself; the device backend asks
  the kernel. Tests compare the two on the same vnd.
- **fsinfo.c** reads the superblock of FFS, FAT and ext2 (read-only) to get
  the used space and the volume label, with no programs to run. For a mounted
  filesystem it uses `statfs(2)` instead.
- **Use of each partition:** `getfsstat(2)` for mounts, `swapctl(2)` for
  swap, fstype `RAID` and `bioctl` information for softraid, and overlap
  with any of these.
- **exec.c** runs the steps of the queue in order (section 5).
- **move.c** copies blocks with a journal (section 5.3).

This is the design of the plan. The files as built have other names in
places (`main.c` for `cli.c`, `io.c` for `dev.c` and `img.c`): see
[development.md](development.md).

### 4.3 The screen

At least 80 by 24. It also works on the serial console (`vt220`), with ASCII
lines when the locale is not UTF-8 (D13). Keyboard only.

```
 disktool  sd1 [SSD 238.5G]  MBR+label  duid 4e5f60718293a4b5            <sd0 sd1>
+-----------------------------------------------------------------------------+
|a| b swap |d|  e /var    |  f /usr    |g| h /usr/local| i | j |   k /home    |
+-----------------------------------------------------------------------------+
  Part      Type      FS      Mount         Size     Used     Free  Flags
  MBR 3     A6 OpenBSD                    238.5G                    active
    a       4.2BSD    FFS2    /             1.0G   180.2M   843.8M  in use
    b       swap      swap    none         22.5G                    in use
    d       4.2BSD    FFS2    /tmp          4.0G     ...
    ...
  free                                     12.4G
  -------------------------------------------------------------------------
  Queue (2): 1. delete sd1j   2. grow sd1i to 15.0G
 [n]ew [d]elete [r]esize/move [f]ormat [c]heck [t]ype [m]ount [i]nfo
 [u]ndo [a]pply [q]uit [?]help                                   preview: on
```

- **The bar** shows each partition in proportion to its size, with very
  small partitions given one cell at least. The selected partition is shown
  in reverse video. Free space is blank.
- **The table** shows the outer entries, and under the OpenBSD partition its
  disklabel partitions, indented. Spoofed letters are shown as "(from MBR)"
  or "(from GPT)" and cannot be changed in the label. A saved spoofed letter
  whose MBR or GPT entry is gone is shown as "stale", and can be deleted.
- **Dialogues:** new partition (letter, size, free space before and after,
  fstype, filesystem, mount point); resize or move (new size, free space
  before, free space after, with the limits shown; sizes take units such as
  `20G`, `512M`, `100%` and `rest`); format; check; type and flags; info (all
  fields, and `dumpfs` for FFS).
- **Preview** is on by default: the bar and the table show the layout after
  the queue. A key switches to the disk as it is now.
- **Apply** shows every step of the queue as text, with the backup file
  names, and asks you to type the disk name to go on.
- The keys follow `disklabel -E` where a key has the same meaning (`a`
  there is "add"; here `n` is "new", because `a` is Apply). D14.

## 5. Apply

### 5.1 The order of steps

For each operation in the queue:

1. Read the disk again, and check it against the model the queue expects.
   A difference stops the queue, and nothing more is written.
2. Check use again (mounts, swap, softraid).
3. Write the backup of the tables, the first time this run writes to the
   disk.
4. Write the tables in this order: first make space (shrink or delete),
   then move data, then grow, then create. A partition is never put on top
   of data that another partition still owns.
5. Read the tables back with the device backend, and check that they are
   what was written.
6. Run the filesystem step (`newfs`, `growfs`, `fsck`, `resize2fs` and so
   on), and stop if it fails. An exit code alone is not proof: after each
   `newfs_msdos`, disktool runs `fsck_msdos -n`; for ext2 it reads the
   superblock itself and uses `fsck_ext2fs -p`, because `fsck_ext2fs -n`
   exits 0 on a bad superblock (Phase 0 results).

At the end, disktool shows the disk as read from the kernel, and the steps
that ran.

### 5.2 Table writes

- **disklabel:** `DIOCWDINFO` with the new label (the same way `disklabel`
  writes it), then `DIOCGDINFO` to read it back.
- **MBR:** write sector 0, then `DIOCRLDINFO`.
- **GPT:** write the backup header and entries first, then the primary
  header and entries, then the protective MBR, then `DIOCRLDINFO`. Both
  headers carry correct CRC32 values. If the primary write fails, the backup
  is still a correct table.
- **Backups** in `/var/backups/disktool/NAME.STAMP/` (NAME: the DUID, or
  the disk's name when it has no disklabel; for an image, in
  `IMAGE.disktool/`): `sectors` (the list of ranges), `mbr.bin` (sector
  0), `gpt-primary.bin`, `gpt-backup-SECTOR.bin`, `label-SECTOR.bin`,
  `label.txt`
  (in the format of `disklabel -R`), a copy of `fstab` when Apply changes
  it, and `restore.sh`, which puts the sectors back with `dd`.
  `disktool restore DIR` does the same in C, checks what it wrote, and
  saves the state before it in a new backup (Phase 4 results).

### 5.3 Move and copy

- The data moves in chunks (1 MiB by default). The direction depends on
  the overlap: from the start when the partition moves to lower sectors,
  from the end when it moves to higher sectors. So the copy never
  overwrites data it has not copied yet.
- The journal is `/var/db/disktool/move.journal`. It is on a filesystem
  that is in use, so it cannot be on the partition being moved. It holds the
  disk DUID, the source, the target, the chunk size, the direction and the
  last chunk done. disktool writes it with `fsync(2)` after each chunk, and
  after a `DIOCCACHESYNC` on the disk.
- **The label changes only at the end**, after the last chunk. Until then
  the label still points at the old place.
- At start, a journal that is left over stops disktool, and it offers two
  choices: finish the move, or put back the chunks already copied. It shows
  which part of the disk holds what.
- Before a move, disktool runs `fsck -n` on the filesystem, and after it a
  full `fsck`. A move of a filesystem with errors needs an extra
  confirmation.
- A copy to another disk is the same, with no overlap. After a copy of FFS,
  the new partition has the same filesystem, but it is on a disk with a
  different DUID, so `fstab` lines do not follow it.

### 5.4 Resize

- Grow FFS: `fsck_ffs -f -p`, then make the partition bigger in the label,
  then `growfs -y`, then `fsck_ffs -p`. `growfs` refuses a filesystem that
  is not marked clean, and leaves it marked "not clean" (Phase 5 results).
- Grow and shrink ext2: with `resize2fs` when the port is installed, on the
  block device only. First `e2fsck -f -p`. To shrink, run `resize2fs`
  first and change the label after; to grow, change the label first and
  run `resize2fs` after. Then `e2fsck -f -n`.
- Swap: label only; the partition must not be in use as swap.
- The disk got bigger: `gpt-fix-end`, then the OpenBSD partition (its area
  in the label follows), then the last partition (Phase 5 results).
- Resize with a move (free space before changes): move first, then grow.

## 6. Command line

```
disktool [-n] [-S size] [-f image] [disk ...]
                                the TUI; -n: Apply only prints the steps
disktool show [-v] [-S size] [-f image] [disk ...]
                                print the disks, as the TUI shows them;
                                -f reads a disk image, -S gives its sector
                                size (found from the GPT if not given)
disktool apply [-n] [-S size] {-f image | disk} FILE
                                run the operations in FILE; -n: only
                                check them and print the steps
disktool restore DIR [disk | image]
                                put back a backup that Apply saved
disktool -V                     print the version
```

A FILE has one operation on each line, the same operations the TUI queues:

```
delete j
resize i size=15G
create l size=rest fstype=4.2BSD fs=ffs2 mount=/srv
format l fs=ffs2
gpt-fix-end
```

The Phase 3 results give the whole format. The TUI can save its queue in
this format (`w`), so a plan made on the screen can be looked at, kept and
applied later. Every test of an operation is a FILE and an expected
result.

## 7. Repository

A new private repository, `p4rol/disktool`, clean from the first commit, under
the ISC licence, with the p4rol identity and `TZ=UTC` (D10). The same layout as the other tools:

```
disktool/
  Makefile            make, make test, make test-root, make install
  src/                C sources (docs/development.md)
  disktool.8          the manual, mdoc
  disktool.fish       fish completions
  README.md
  LICENSE
  docs/plan.md        this file
  docs/development.md how disktool works, and its tests
  docs/writing.md     writing rules, glossary, retired words
  tests/
    test_unit.c       the model, the operations and the journal, no I/O
    mkimg.c, images/  test images from .spec files (no root)
    golden/           what show, apply -n and the screen print
    ops/              one FILE for each case
    root/             vnd tests, run in the test VM only
    test_docs.sh      README and manual against the code and the rules
    test_fish.sh      the completions against the program
```

The layout above is the one of 0.9.0; the first plan had `tests/unit/` and
`tests/img/`.

User-visible text follows the writing rules of ntpgeo, dhcptool and
unboundtool (`docs/writing.md`), and UK spelling.

## 8. Tests

- **Unit tests** of model.c and ops.c: every rule of section 1 and every
  check of section 5.1, on models built in C. No disk, no root.
- **Image tests** (no root): `makefs`, `newfs_ext2fs -F` and the tool itself
  build disk images with MBR, GPT and labels. The tests cover the image
  backend, `show`, `apply -n` and the table writes. Images include the odd
  cases: a filesystem on `c` with stale `a` to `k` (section 2), a label with
  spoofed letters, a GPT with a wrong CRC, a backup GPT that is not at the
  end, 4096-byte sectors, a label outside the OpenBSD partition, and
  overlapping partitions.
- **FAT sizes:** `newfs_msdos` at a list of sizes, with 3072 MB among them,
  each followed by `fsck_msdos -n`. disktool must catch the 3072 MB case
  (Phase 0 results).
- **Golden output** of `show` for each image, as in ntpgeo.
- **Root tests** (in the test VM, D7): `vnconfig` an image, then run each
  operation with the device backend. Then `fdisk` and `disklabel` must read
  back the same tables (rule 7), and `fsck -n` must pass on each filesystem.
- **Random tests** (gate G1): random queues of operations on vnd. After each
  Apply, disktool's view, `disklabel`'s view and `fdisk`'s view must agree,
  and every filesystem that the queue did not touch must have the same
  checksum as before.
- **Crash tests** (gate G2):
  - stop the move with `kill -9` at a random chunk on a vnd, then finish it
    and put it back, 200 times each, and compare checksums;
  - a real power cut: a hard stop of the test VM during a move on its
    second disk, then the same checks after the next boot.
- **TUI tests:** a small set run in a detached tmux(1) session of 80 by 24:
  `send-keys` for the keys, `capture-pane` for the screen and `pipe-pane`
  for the bytes (as in spike S2): start, keys, a resize of the terminal, and
  ASCII mode. Logic is tested below the TUI, so these stay
  few.
- **Safety test of the test build:** the test build refuses any disk not on
  its list, and always the system disk of the test VM. A test checks this.
- **Test disks:** raw images, not qcow2, for the VM's test disks. On qcow2,
  `newfs_msdos` of 3 GB took about 8 minutes, at about 25 writes a second.

As in the other repositories, a change runs only the tests it can affect.

## 9. Phases

Effort is in working days, as a rough guide.

### Phase 0: spikes (3 days)

- **S0, kernel** (in the test VM, on vnd): the facts still to be proved in
  section 2: the label sector, `DIOCRLDINFO` after an MBR or GPT write,
  spoofed letters, the `EBUSY` cases, the pledge promise, and how
  `DIOCWDINFO` behaves on vnd.
- **S1, tools on vnd:** `newfs`, `growfs`, `newfs_msdos`, `newfs_ext2fs`,
  `resize2fs`, `e2label` and `fatlabel`: their flags, exit codes and output,
  and what `-N` and `-n` print.
- **S2, terminal:** a curses test screen over SSH, in tmux, and on the
  serial console of a VM. Line drawing in UTF-8 and ASCII.
- **S3, automatic layout:** can `disklabel -A` print its layout with no
  write, or do we copy its rules from `editor.c`?

Gate G0: every spike passed, or the plan is changed to match.

### Phase 0 results, 2026-12-25

All on the test VM (OpenBSD 8.0 amd64, D7), on its two blank test disks
`sd1` (4 GB) and `sd2` (8 GB) and on vnd. The system disk was never named.

**S0, kernel: passed.** The facts are in section 2. In short: the label is in
sector 1 of the OpenBSD partition; `DIOCGPDINFO` shows the spoofed letters
and reads the MBR again each time; `disklabel` saves spoofed letters, which
can go stale; a mounted partition cannot move or shrink (`EBUSY`) but can
grow; the kernel accepts a new partition on top of a mounted one; pledge
`disklabel` covers the ioctls; `DIOCWDINFO` works on vnd.

**S1, filesystem tools: passed, with findings.**

| Tool | Result | What disktool does |
|---|---|---|
| `newfs -O 2`, `newfs -N` | work | as planned |
| `growfs -N`, `growfs -y` | work; refuses a mounted filesystem ("Device busy"); exits 1 when there is nothing to grow; leaves the filesystem "not clean" | runs `fsck_ffs -p` after it |
| `dumpfs -m` | prints the `newfs` command of a filesystem | info screen |
| `newfs_msdos` | **at 3072 MB (6291456 sectors) it made a FAT32 that `fsck_msdos -n` rejects** ("FAT size too small"); 33 MB to 4000 MB otherwise good; found twice | `fsck_msdos -n` after each format; a test |
| `fsck_msdos -n` | exit 0 good, 8 bad | as planned |
| `newfs_ext2fs` | needs fstype `ext2fs` in the label (or `-I`); `-v` sets the volume name | sets the fstype first |
| `fsck_ext2fs -n` | **exits 0 on a bad superblock**; `-p` exits 8 | own superblock check; `-p` |
| `resize2fs` (port) | raw device: sees "0 blocks" and refuses. Block device: shrink to 512 MB and grow to 1 GB, `e2fsck -f -n` clean after each; refuses a mounted filesystem | block device only |
| `e2label` (port) | raw device: the write fails, and the superblock was damaged after it. Block device: works | block device only |
| `fatlabel` (port) | raw device: fails (unaligned read). Block device: reads and writes | block device only |
| `mkfs.fat` (port) | does not start: the package does not install its dependency `libudev-openbsd` | not used |

The `newfs_msdos` case may be worth a bug report to OpenBSD; that is the
user's choice.

**S2, terminal: passed.** A curses test
screen ran in tmux at 80 by 24 with `TERM` `xterm-256color` and `vt220`, in
the C and UTF-8 locales. Lines use the VT100 alternate character set
(`ESC(0`) in every case, which serial consoles support; block characters
appear only with UTF-8. `vt220` has no colours, so the selection uses
reverse video. Images of the screens, rendered from tmux `capture-pane -e`,
showed two mistakes in the test screen, both fixed in it and rules for
disktool:

- a full-block character (U+2588) in reverse video is drawn in the
  background colour, so it is invisible: use one or the other;
- reverse video on top of a colour pair swaps the colours twice: the
  selection uses the colour pair when there are colours, and reverse video
  when there are none.

The user looked at the fixed screens (UTF-8 with colours, C with colours,
`vt220` in C) and accepted them on 2026-12-25.

**Gate G0: passed, 2026-12-25.**

**S3, automatic layout: passed.** `disklabel -A DISK` prints the automatic
layout, with mount points, and writes nothing. On a disk with no label it is
the same layout as `disklabel -w -A` (the installer's way) and as `A` in
`disklabel -E`. On a disk that still had an old label, the offsets differed
by 32 sectors, so disktool asks `disklabel -A` for the layout of the disk as
it will be, and checks the result. We do not copy `editor.c`. (Changed in
Phase 7: `disklabel -A` reads the tables of the disk with `DIOCGPDINFO`, so
it cannot give the layout of tables that are only in the queue. disktool
now has a copy of the rules, and a test compares the two.)

### Phase 1: read and show (0.1.0, 8 days)

model.c, mbr.c, gpt.c, label.c, fsinfo.c, both backends, and use detection.
`disktool show`. Image tests and golden output. Nothing writes.

### Phase 1 results, 2026-12-25

`disktool show` reads the MBR (with logical partitions), the GPT (both
copies, with CRC checks) and the disklabel, from a disk or from an image
file. It finds FFS1, FFS2, ext2/3/4, FAT12/16/32 and NTFS, and the mounted
partitions, active swap and `fstab` mount points. It marks overlaps, data
in use under another partition, a filesystem on `c`, letters from the MBR or
GPT, stale letters and partitions outside the OpenBSD area. It opens the
disks, then calls `pledge("stdio")` before it reads them.

Tests: 62 unit checks, 17 disk images made by `tests/mkimg` from
`tests/images/*.spec` with golden output, and `tests/root/test_backends.sh`.
The root test runs in the test VM. It attaches each image to `vnd0` and
checks that the disk backend gives the same output as the image backend,
and that disktool agrees with `disklabel` and `fdisk`. It also checks
mounted partitions, on a partition and on `c`. All 18 checks pass. The test
found one mistake: disktool used the GPT of a disk with a hybrid MBR, where
the kernel uses the MBR (section 2).

### Phase 2: the TUI, read-only (0.2.0, 8 days)

The screen of section 4.3: disk list, bar, table, info, help, terminal
resize and ASCII mode. No queue yet. Useful at once as a viewer.

### Phase 2 results, 2026-12-25

`disktool` with no command opens the screen of section 4.3 on all disks,
or on the disks and images (`-f`) given. It opens them, starts curses
(which reads the terminfo file), then pledges `stdio tty` before it reads
a sector. The screen has:

- the title, with the disk list on the right (or "disk N of M" when the
  names do not fit); tab and the left and right arrows change the disk,
  and each disk keeps its own selection;
- the bar: free space first, then `c` when it holds data, then the
  partitions, so that a partition is drawn over free space and over `c`.
  Each segment starts with a line, and has one cell at least. The 0xEE
  entry of a hybrid MBR is not in the bar, because it covers the others.
  The selected row is marked in the bar: a container (the disk, the
  OpenBSD partition, an extended partition, `c`) marks what is in it, and
  a letter from the MBR or GPT marks its entry;
- the table, in disk order: the disk row, the MBR or GPT entries with
  logical partitions indented, the disklabel partitions under the OpenBSD
  partition (`c` last), and free space. The Notes column shows the most
  important note, in red when it tells of a fault or a risk; the line under
  the table shows all the notes of the selected row;
- info (enter or `i`) with every field of the selected row, and on the
  disk row the warnings; help (`?`). Both scroll when they are taller than
  the screen;
- terminal resize, and a message when the terminal is smaller than 80 x 24.

The rules of spike S2 hold: the selection uses a colour pair when there are
colours and reverse video when there are none, and the bar uses spaces with
a background colour. Lines use the curses ACS characters, which curses
draws as ASCII on a terminal that has no line drawing (D13). `NO_COLOR`
turns colours off.

The words of the notes moved from `show.c` to `view.c`, which both `show`
and the screen use; the `show` golden output did not change. `view.c` has
no I/O, so the rows, the bar and the info lines have unit tests.

Tests: 103 unit checks, 18 images with golden `show` output (a new one has
20 GPT entries, to test scrolling), and `tests/test_tui.sh`. That test runs
the screen in tmux(1) on the images, sends keys, and compares 17 screens
with golden text: colour and vt220 terminals, three disks, info, help,
scrolling, resizing, and the message when there is no terminal. The colour
runs use `TERM=screen-256color`, the terminal that tmux is: with another
`TERM`, tmux sends keys such as End in a form that curses does not know.
The screen also ran as root on the test VM's own disks.

### Phase 3: queue, checks and preview (0.3.0, 10 days)

ops.c with create, delete, type, flags, mount point, format and check.
Preview, undo, the FILE format, `apply -n`, and `w` to save the queue. Unit
and FILE tests. Still nothing writes.

### Phase 3 results, 2026-12-25

`src/ops.c` parses, checks and applies operations on the model in memory.
Nothing writes: `disktool apply` without `-n` stops with exit 2.

**FILE format.** One operation on each line: `OP TARGET key=value ...`.
`#` starts a comment. A value with blanks goes in double quotes. TARGET is
a letter `a` to `p`, or `mbrN` or `gptN` for an MBR or GPT entry. The
operations:

| Operation | Keys |
|-----------|------|
| `init gpt`, `init mbr` | none; only on a disk with no table |
| `create L` | `size`, `at`, `fstype`, `fs`, `mount`, `label` |
| `create gptN`, `create mbrN` | `size`, `at`, `type`, `fs`, `label`, `name` and `bootable` (GPT), `active` (MBR) |
| `delete T` | none |
| `type T` | `fstype=` (a letter) or `type=` (an entry) |
| `flags T` | `active`, `name`, `bootable` |
| `mount L` | `path=` (empty: no fstab line) |
| `format T` | `fs=`, `label=` |
| `check T` | `repair=yes` |

Entry types are `openbsd`, `efi`, `msdata`, `linux` and `swap`, or a hex
MBR type or a GPT GUID. `fs` is `ffs1`, `ffs2`, `fat16`, `fat32`, `ext2`,
`swap` or `none`.

**Sizes.** A plain number is sectors. `K`, `M`, `G` and `T` are bytes
(1024-based). `N%` is a share of the free space, and `rest` is all of it.
With no `at=`, the partition starts on the first 1 MiB boundary in the
first free space where it fits.

**Filesystem and fstype.** No `fs` and no `fstype` gives 4.2BSD with ffs2.
`fstype=swap` gives swap. Another fstype gives no filesystem. An `fs` that
does not agree with the fstype is refused.

**Rules.** Each operation is checked against the disk as it is after the
operations before it:

- nothing in use (mounted, swap, softraid) is deleted or given a new type,
  and nothing mounted or in use as swap is checked;
- nothing is formatted when it is in use or lies on top of data in use;
- a letter that comes from an MBR or GPT entry is changed through its
  entry: `delete`, `type` and `format` refuse the letter;
- `c` cannot be deleted, formatted or given a new type; `mount c` and
  `check c` are allowed;
- free space under `c` is not free when `c` holds a filesystem or is in
  use (this also changed the free rows of `show`);
- the OpenBSD entry is not deleted while the disklabel has letters of its
  own; deleting another entry also drops its letter;
- the first `create` of a letter makes a new disklabel over the OpenBSD
  entry (or over the whole disk when there is no table); its DUID is
  shown as `<new duid>`;
- logical and extended entries are refused in this release.

**Steps.** For each operation, `dt_op_steps` compares the disk before and
after it and prints the steps that Apply will run: the table and disklabel
changes, `newfs -O 1|2`, `newfs_msdos -F 16|32` then `fsck_msdos -n`,
`newfs_ext2fs` then `fsck_ext2fs -p`, `fsck_ffs -f -n|-y`, and fstab lines
by DUID (with a backup of `/etc/fstab`). It also says which filesystem is
lost.

**apply -n.** `disktool apply -n [-S size] {-f image | disk} FILE` reads
FILE (or standard input for `-`) before `pledge("stdio")`, checks every
line, and prints `FILE:LINE: text: reason` with exit 1 at the first error.
With no error it prints each operation with its steps, then the disk after
the queue as `show` prints it.

**The screen.** Each disk has a queue. The screen shows the preview: the
disk after the queue. Rows that the queue changes have a note
(`new ffs2`, `format fat32`, `check`, `changed`). The line under the table
shows the queue. Keys: `n` new (a new MBR or GPT on a blank disk), `d`
delete, `f` format, `c` check, `t` type and flags, `m` mount point, `u`
undo, `p` the disk now or the preview (no changes in "now"), `a` the steps
in a dialogue, `w` save the queue in FILE format. A form asks for the
values; an error from the checks shows in the form, and the form keeps its
values and the selected field. `q` asks before it quits when a queue is not
empty. The screen pledges `stdio tty wpath cpath`, with unveil(2) for the
current folder and `/tmp`, so that `w` can write the file.

`dt_disk_check` can now run again on a changed disk: it clears what it
found before. The preview is the disk as read, with each operation applied
in order. Undo drops the last operation and makes the preview again.

`show` now lists MBR entries in index order (entry 3 before the logical
entries 4 and 5), and prints `new` before a new table or disklabel.

Tests: 189 unit checks; 13 FILE tests in `tests/ops/` with golden
`apply -n` output, and a check that `apply` without `-n` stops; 18 images
with golden `show` output; and 34 screens in `tests/test_tui.sh`, which now
also makes, deletes and undoes a partition, toggles the preview, opens the
steps, saves the queue (and compares the file), and quits with a queue.

### Phase 4: Apply for tables and new filesystems (0.4.0, 10 days)

exec.c: table writes, backups, `restore`, read-back, `newfs`, `newfs_msdos`,
`newfs_ext2fs` and the `fsck` programs. Root tests in the test VM.

Gate G1: the random tests of section 8 pass 1000 queues with no difference,
and `restore` puts back every backup that the tests make.

### Phase 4 results, 2026-12-26

`src/exec.c` runs a queue, `src/write.c` builds the sectors of an MBR, a
GPT and a disklabel, and `src/io.c` writes them. `disktool apply` without
`-n` asks for the disk's name (the image's file name), then writes.

**Spike W0** (on vnd, in the test VM):

- raw writes to sector 0, the GPT sectors and the label sector are
  allowed; the kernel sees raw table writes only after `DIOCRLDINFO`;
- with a disklabel on the disk, the kernel shows no letters for MBR or GPT
  entries that the label does not have;
- `DIOCWDINFO` on a disk with no label writes it at the OpenBSD start + 1;
- `DIOCWDINFO` lets a mounted partition change: rule 4 of disktool is the
  only guard;
- the kernel leaves the DUID zero: disktool makes it.

**Pledges.** `swapctl(2)` needs `vminfo`. The `disklabel` promise allows
`DIOCGDINFO`, `DIOCGPDINFO`, `DIOCRLDINFO` and `DIOCWDINFO`, not
`DIOCSDINFO`. `unveil(2)` of a folder that does not exist does not cover
what is made in it later: Apply makes the backup folder first. Apply runs
with `stdio rpath wpath cpath proc exec disklabel vminfo`, and unveils
`/dev`, `/sbin` (x), e2fsck (x, if it is there), `/etc/fstab`, the backup
folder and the image.

**Each operation:**

1. read the disk again, with fresh uses, and compare its tables with the
   queue's model; a difference stops the queue;
2. apply the operation to what was read, so the rules run again;
3. before the first write: save every sector range that any state of the
   queue touches;
4. outer table: the GPT backup copy, then the primary, then sector 0 if it
   is not protective yet; then `DIOCRLDINFO`;
5. disklabel: `DIOCWDINFO` on a disk, a raw sector on an image;
6. read back, and compare;
7. tools: `newfs`, `newfs_msdos` or `newfs_ext2fs`, then a look at the
   superblock, then `fsck -n` (FAT), `fsck_ext2fs -f -p` after disktool's
   own ext2 check, or `fsck_ffs`; then the fstab line.

Operations run in the user's order. Child tools get `/dev/null` as
standard input, and each command line is printed before it runs.

**Images.** Apply writes only the tables of an image. A queue that needs
`newfs`, `fsck` or fstab on an image is refused before anything is
written: attach the image with vnconfig(8) and apply to the vnd.

**Backups and restore.** See section 5.2. The folders are never deleted.
`disktool restore DIR [disk | image]` is written in C, not a call of
`restore.sh`: it refuses a disk with anything in use, saves the current
state first, writes the ranges, reads them back and runs `DIOCRLDINFO`.
`restore.sh` stays in each folder for a system without disktool.

**Letters of MBR and GPT entries.** A new disklabel keeps the letters
that the kernel would show for the entries (from `i`, in entry order),
with fstype MSDOS, EXT2FS or NTFS. `format`, `check` and `create` with
`fs=` of an entry with no letter on a disk with a label add one, and the
steps say so, because newfs and fsck need a device.

**FAT.** newfs_msdos's own choices are not safe:

- at 8M FAT16 its cluster size gives too few clusters;
- at 64M FAT32 with 512-byte clusters, and at 3G FAT32, its FAT is a
  cluster or two too small, and `fsck_msdos -n` fails on the new
  filesystem; disktool's superblock check finds it too.

disktool now gives `-c` (cluster size) and `-a` (FAT size, computed so
that every cluster fits). FAT16 takes 3M to 2047M; FAT32 takes 33M or more
with 512-byte sectors; the messages give the limits for the sector size.
On MBR, `type=msdata` gives 0E with `fs=fat16` and 0C otherwise.

**Old superblocks.** A newfs leaves the superblocks of other kinds where
it does not write (an FFS2 superblock at 64K under a small ext2, for
example), and the old one is found first. Before each newfs, Apply clears
the first 512K of the partition, but not the disklabel sector.

**The disklabel sector.** When `a` starts at the start of the OpenBSD
area, the disklabel sector is inside it. FFS keeps out of its first 8K,
and swap out of its first page; ext2 and FAT write there. `create` and
`format` refuse ext2 and FAT on a partition that holds the disklabel
sector, and say where the partition can start.

**check** refuses a filesystem whose superblock says it is larger than
its partition: fsck would read past the end, and a repair would write
there. (An old superblock can say so after a partition is made smaller.)

**FFS fields.** A new 4.2BSD partition gets fsize 2048, bsize 16384 and
cpg 1 in the disklabel, as disklabel(8) gives it; newfs writes its own
values later. `fsck_ffs` stops with SIGFPE on an FFS2 whose disklabel
says fsize 0: the test images had 0, and now have these values too.

**fstab.** A line is `DUID.L path ffs|msdos|ext2fs rw 1 2`. The old file
goes in the backup folder; the new one is written beside it and renamed
over it.

**The screen.** `y` in the steps box (`a`) asks for the disk's name in a
form, leaves curses, runs the queue on the terminal, and waits for Enter.
Then the screen reads the disk again and the queue is empty; if Apply
stopped before its backup, the queue stays. The screen now pledges `stdio
tty rpath wpath cpath proc exec disklabel vminfo` and unveils at start
what Apply may need, with the folder above the backup folder so that it
makes no folder just to look.

**e2fsck.** When `/usr/local/sbin/e2fsck` (e2fsprogs package) is there,
`check` of ext2 runs `e2fsck -f -n|-y` in place of `fsck_ext2fs`, on the
block device: on the raw device, e2fsck finds the disk one block too
small, and `-y` stops there. Exit 1 after `-y` is a repair, not a
failure. disktool reads the ext2 superblock first, so that e2fsck does
not look for a backup superblock where no ext2 is. disktool looks for
e2fsck before unveil and pledge, and unveils it `x`.
`DISKTOOL_E2FSPROGS=none` makes check use fsck_ext2fs (for tests; it cannot
name another program). A new ext2 still gets `fsck_ext2fs -p` after
newfs_ext2fs.

**The test build** (`make disktool-test`, `-DDT_TEST`) writes only to the
disks in `DISKTOOL_TEST_DISKS`, never to the disk of `/` (by name or by
DUID), and takes `DISKTOOL_BACKUPS` and `DISKTOOL_FSTAB`.

**Base tools found wrong:**

- `fsck_ffs` stops with SIGFPE on an FFS2 when the disklabel gives fsize
  0 (see "FFS fields"); also on old data where no filesystem is;
- `fsck_ext2fs -f` reads past its block map in pass 5 (it tests the map
  before it tests the end of the filesystem) when the last group ends
  after the end of the map. Where malloc puts the map decides whether
  this stops it with SIGSEGV: about 1 run of 15 on an 8M ext2, each run on
  most ext2 with 1K blocks from 64M to 511M (made by newfs_ext2fs). The
  read changes nothing, so disktool runs `fsck_ext2fs` again when it stops
  on SIGSEGV, at most 5 times; then Apply stops, says that the fault is in
  fsck_ext2fs and that e2fsck (e2fsprogs package) can check the
  filesystem, and says which operations are done (`test_apply.sh`,
  scenario 9). `test_random.sh` counts such a stop apart, and checks that
  the disk is as apply -n shows it after the operations that were done.
  The fix in fsck_ext2fs is to test the end first. Decision (the user,
  2026-12-26): `check` uses e2fsck when the e2fsprogs package is there
  (see "e2fsck" below);
- vnd(4) on a sparse file: in some runs, sectors that newfs_msdos had
  written read back as data of files deleted before. The root tests use
  files written in full;
- on the test VM, raw writes to sd1 and sd2 run at about 23 a second
  (newfs_msdos writes one sector at a time), so a large FAT32 there takes
  many minutes: `test_fat.sh` puts its sizes on vnd, in `/tmp` up to 1G,
  and all of them with `FAT_DIR=/usr/obj`.

**Tests.** `make test`: 250 unit checks, 18 show images, 18 ops checks,
40 screens, 28 licence notices. Root tests in the test VM: `test_apply.sh`
10 tests, `test_backends.sh` 19 checks, `test_fat.sh` 31 checks (14
FAT16 and 14 FAT32 sizes from 3M to 8191M, and the 3 sizes it refuses).
`test_random.sh` found the stale superblocks, the disklabel sector in
ext2 and FAT, check of a too-large filesystem and the fsck_ext2fs fault
(each now has a test). **G1 passed** on 2026-12-26: 1020 queues with no
difference, in four runs on three test VMs at the same time (seeds 2026
to 2029; 446 queues with fsck_ext2fs, 574 with e2fsck). After each queue
that made a backup, `disktool restore` put the tables back as they were.
`test_random.sh -k DIR` keeps the disk of a failure, for a later look.

### Phase 5: resize (0.5.0, 6 days)

Grow FFS, grow and shrink ext2 (with the port), swap, `boundend`, and "the
disk got bigger": backup GPT to the end, then the OpenBSD partition, then the
last partition, then the filesystem.

### Phase 5 results, 2026-12-26

**Spikes R0 to R3** (on vnd, in the test VM):

- a vnd whose image file grows shows the new size in `disklabel` (total
  sectors, and `c` in memory), but the GPT keeps its backup header and its
  last usable sector at the old end, and the MBR entry keeps its size;
- the kernel keeps the OpenBSD area (`boundstart`, `boundend`) of the
  disklabel on the disk: with a disklabel alone, and with an MBR entry made
  larger by `fdisk -e`, `boundend` stays at the old end. So the area must be
  written, and the plan's `boundend` step is real;
- `growfs -y` works on the raw device and on the block device; it exits 1
  on a filesystem that is not clean and when there is nothing to grow, and
  refuses a mounted one ("Device busy");
- `resize2fs` on the block device grows and shrinks ext2 with 1K and 4K
  blocks, and rounds a size in K down to whole blocks; it exits 1 when the
  size is past the end of the partition or under its minimum, and refuses
  a mounted filesystem. On the raw device it found the partition 4 blocks
  too small, and the filesystem had errors after it: disktool gives it the
  block device only. `e2fsck -f -p` exits 1 after a repair. The data was
  the same after each grow and shrink;
- R3, after the random test found it: growfs of OpenBSD adds whole
  cylinder groups only. It leaves out a last group that is not whole
  ("Warning: N sector(s) cannot be allocated"), and when the filesystem
  then does not grow, it exits 1 ("not enough new space"). `growfs -N -s`
  on FFS1 and FFS2 of three sizes gave the same rule each time: the new
  size in fragments, rounded down to whole groups (`fs_fpg`), must be
  larger than the old one. growfs also refuses a partition whose fstype
  in the label is not 4.2BSD ("can only grow ffs partitions").

**The operations.** In a FILE, as in the queue of the screen:

| Operation | Keys |
|-----------|------|
| `resize T` | `size` |
| `gpt-fix-end` | none, and no target |
| `area` | `start`, `end`; no target |

- `resize` gives a letter or an entry a new size; its start stays (a move is
  Phase 6). `size=` takes the units of `create`; `rest` and `N%` count from
  the most the partition can be: up to the next partition, or the end of
  the OpenBSD area (letters) or of the usable sectors (entries).
- FFS grows only, and by whole cylinder groups: disktool reads `fs_fpg`
  and `fs_dblkno` in the superblock, refuses a size that adds no group
  ("a must be 64.0M (131072 sectors) at least"), and the step shows the
  size that growfs makes when part of the partition stays unused. The
  letter must have fstype 4.2BSD (`type a fstype=4.2BSD` first), and an
  FFS that the queue makes cannot grow in the same queue (its groups are
  not known yet). ext2 grows and gets smaller, with e2fsprogs; disktool
  refuses a size under the data in use, and resize2fs refuses one under its
  own minimum before the label changes. Swap and a partition with no
  filesystem change in the tables only. FAT, NTFS, ext3 and ext4 are
  refused, and so is a filesystem whose superblock shows a fault.
- Nothing in use is resized (rule 4: mounted, swap, softraid, on top of data
  in use). The OpenBSD partition itself can grow while its letters are
  mounted, because its letters do not change (`test_resize.sh` does so).
- A resize of the OpenBSD entry moves the end of the area with it, and
  cannot cut a letter or the disklabel sector. `c`, when it holds nothing
  and is smaller than the disk (a disk that has grown), covers the whole
  disk again. A letter of an MBR or GPT entry follows the entry.
- ext2 in an entry needs a device: when the entry grows and the label has
  no letter for it, the tables give it one and the first `e2fsck -f -p`
  runs after them; a shrink needs the letter first (`check gptN` adds one).
- `gpt-fix-end` moves the backup GPT to the last sector and the usable
  sectors to the end. Apply writes the protective MBR again when its 0xEE
  entry does not reach the end of the disk.
- `area` sets the OpenBSD area of the disklabel: `end` is the first sector
  after it, as `boundend`; `start=min` and `end=max` are the start and end
  of the OpenBSD entry, or of the disk when there is no table. Each letter
  must stay inside. `c` follows as above.
- `show` warns when `c` ends before the end of the disk ("the disk may have
  grown"). In the preview, the warnings that the queue fixes are gone.

**Steps.** A grow of FFS: `fsck_ffs -f -p` (the plan had `fsck -n`, but
growfs refuses a filesystem that is not marked clean, and `-n` does not
mark it), the label, `growfs -y`, `fsck_ffs -p`. ext2: `e2fsck -f -p`
(resize2fs wants a checked filesystem), then `resize2fs DEV NK` after the
tables when it grows and before them when it shrinks, then `e2fsck -f
-n`. Apply reads the superblock before and after. A failed check or a
failed resize2fs before the tables stops the queue with the tables as they
were (`test_resize.sh` damages an ext2 to see it).

**Backups.** The backup GPT is saved by its place, `gpt-backup-SECTOR.bin`:
after `gpt-fix-end` a queue has two places, and one name would have joined
them into one range from the old end to the new end.

**The screen.** `r` on a partition asks for the new size, with the most it
can be. `r` on the disk row lists what a disk that has grown needs
(`gpt-fix-end`, the OpenBSD entry to `rest`, `area end=max`, the last
letter to `rest`), with the lines that apply -n takes, and queues them
after `y`. The key line shows `r resize` in place of `m mount`, which help
still lists: the line has room for nine keys at 80 columns.

**Tests.** The test variable `DISKTOOL_E2FSCK` is now `DISKTOOL_E2FSPROGS`:
`none` turns off e2fsck and resize2fs. `make test`: 309 unit checks, 20 show
images (`mbr-grown` and `label-grown` are new), 27 ops checks (9 new FILE
tests), 45 screens, licence. Root tests in the test VM: `test_resize.sh`
(new, 8 tests) grows FFS1 and FFS2, grows and shrinks ext2 in letters and in
GPT entries, with and without a disklabel, and grows disks with a GPT, an
MBR and a disklabel alone, with 8M of random data in each filesystem and
`fsck`, `fdisk` and `disklabel` after each queue; then `disktool restore`.
It also stops at fsck_ffs on an FFS that fsck_ffs refuses, before the label,
and grows an FFS to the smallest size that disktool gives for a new cylinder
group, and to one sector less (refused). `test_apply.sh` passes its 11
tests, and `test_fat.sh` its 25 sizes. `test_backends.sh` leaves out `c`
when disktool warns that it is stale: disklabel(8) shows the `c` of the
kernel, which has the size of the disk (R0). `test_random.sh` now draws
`resize`, `gpt-fix-end` and `area` too, and grows the disk by 32M now and
then. Its first runs (about 230 queues) found the two growfs faults of R3,
which wrote the label and then stopped at growfs, and two faults of the
test: its `apply -n` did not get `DISKTOOL_E2FSPROGS`, and the FFS2 of
makefs in the test images, which fsck_ffs refuses, stopped resizes (the test
now counts those apart, as it does for the fsck_ext2fs fault). The next runs
found a fault of Phase 4: `format gpt0 fs=ext2` on an entry of another type
(EFI, Microsoft data) stopped at newfs_ext2fs, which refuses a letter whose
fstype is not ext2fs, and the letter that the kernel makes for an entry has
the fstype of its type. disktool now gives newfs_ext2fs `-I` there, and the
step says why (`test_apply.sh` test 11, `format-entry-any-fstype.ops`). They
also found that any label write on a disk that has grown stopped at the read
back ("partition c changed"): disktool wrote the stale `c` of the disk, and
the kernel gave `c` the size of the disk. Now each operation that changes
the label also makes a stale `c` that holds nothing cover the whole disk,
with a step that says so, as `area` does; so does a format with FFS, as
newfs writes the label too (`test_resize.sh` test 8,
`grown-label-write.ops`). `rule7` of the root tests leaves out `c` while
disktool warns that it is stale.
With all the fixes, three runs of 200 queues on three test VMs (seeds
5004, 5009, and 5008 with `DISKTOOL_E2FSPROGS=none`) applied 588 queues
with no failure; runs before the last fixes passed 907 queues more.

### Phase 6: move and copy (0.6.0, 12 days)

move.c with the journal, resume and put-back; copy to free space and to
another disk.

Gate G2: the crash tests of section 8 pass, with the user watching one real
power-cut test.

### Phase 6 results, 2026-12-27

**The operations.** In a FILE, as in the queue of the screen:

| Operation | Keys |
|-----------|------|
| `move T` | `at` |
| `copy T` | `to`, `at`, `type` |

- `move` gives a letter or an entry a new start; its size stays. `at=`
  takes a sector or a size (`2G`). The OpenBSD partition does not move
  (D6): its letters would all move with it.
- `copy T to=U` makes the new partition U, of the size of T, with its data.
  `at=` is its start; with no `at=`, the first free space where it fits.
  `type=` is the type of a new MBR or GPT entry. `T` can be `DISK:T` (such
  as `sd1:a` or `other.img:gpt0`): a copy from another disk. Its source is
  read again at Apply, and must be where the queue found it, with the same
  filesystem, and not in use; the sector sizes must be the same. On the
  screen, a copy from another disk needs an empty queue on that disk, as
  the copy reads the disk as it is now.
- A letter of a moved entry follows it. An entry with a filesystem that
  disktool checks, with no letter, on a disk with a disklabel, is refused:
  `check gptN` gives it a letter first. A copy to an entry gets a letter as
  a new entry does.
- Swap moves in the tables only: its data is of no use after a restart.
  A filesystem that disktool does not know (no kind, or NTFS) moves as
  blocks, with no check.
- Nothing in use moves or is copied (rule 4).
- A FAT copy keeps its hidden-sectors field, and an ext2 copy keeps its
  UUID: both are copies of the blocks. fstab lines do not follow a copy.

**Steps.** A move: the check before (`fsck_ffs -f -n`, `fsck_msdos -n`,
`e2fsck -f -n` or `fsck_ext2fs -f -n`), the data, the tables, the
journal removed, the check after. The plan had a full `fsck` after; the
data is a copy of a filesystem that passed the check before, so `-n` is
enough, and a failed check stops the queue with the tables written. A
filesystem with errors is refused (the check before stops the queue),
not moved after an extra question as the plan said: a move with errors
gives nothing that a repair first does not give. A copy: the check of the
source, the data, then the tables; it needs no journal, as the tables
change only after the data, and the source does not change.

**The journal** (`/var/db/disktool/move.journal`; for an image, in
`IMAGE.disktool/`): 4096 bytes of text with the move (disk, DUID,
sectors, source, target, length, chunk size, mode, the label sector) and
a CRC, written once; then two slots of 512 bytes with the state (copy,
back or tables, the chunks done, a sequence number and a CRC), written
in turn, so that a torn write leaves the state before it; then the head
and the data of one chunk. Each write is followed by `fsync(2)`, and the
disk of the journal has its write cache flushed too. The journal is written as
`move.journal.new`, then renamed: the crash test found that a kill while
the journal was made left a file that resume could not read, and nothing
started until it was taken away by hand. Before the rename no chunk has
moved, so a stop there leaves the disk as it was, and no journal.

**Chunks.** 1 MiB. They go from the start when the partition moves to
lower sectors, and from its end when it moves to higher ones. When the
move is shorter than a chunk, a chunk is written over a part of its own
source, and a stop in that write leaves a chunk that cannot be read
again: then each chunk goes in the journal first ("buffered"), and after a
stop it is written from there. After each chunk, `DIOCCACHESYNC` on the
disk, then the slot.

**The label sector.** It is never written, and its copy is zeros. FFS
leaves its first 8K alone, so `a` at the start of the OpenBSD area (label
sector in its first 8K) moves; any other partition that holds the label
sector is refused.

**pledge.** pledge(2) allows no `DIOCCACHESYNC`, with any promise: the
kernel stops the process with SIGABRT. So before its pledge, disktool
starts a child that opens the disks of the command line and the disk of
the journal, then sees no file (`unveil`), and only flushes the write
caches on a byte from a socket. fsync(2) does not flush the write cache of
a disk, so the journal needs it too. Apply starts the child only when the
queue has a move or a copy; the screen and `resume` start it for each
disk (not for images). The root
test found this: every move on a real disk stopped at its first chunk.
Images use `fsync(2)`, so the image tests could not.

**Resume.** While a journal is there, the screen and Apply do not start,
and `show` warns and exits 1; each says which part of the disk holds what
and names `disktool resume`. `resume` with no action prints the same.
`finish` copies the rest and writes the tables; `back` puts the copied
chunks back, in the reverse order, and the tables stay. Each can follow a
stop of the other. After "tables" (the data is all at the new place),
only `finish` runs. `resume` checks the sectors, the sector size and the
DUID of the disk against the journal, and runs only the move, not the rest
of its queue. The screen makes `/var/db/disktool`, as Apply does.

**The screen.** `v` moves the selected partition: the new start is a
sector, `+SIZE` or `-SIZE` from where it is, `start` or `end` of the free
space around it. `y` copies it: the disk (a choice of the disks on the
screen), the new partition, and its start. A copy to another disk goes in
the queue of that disk, which the screen then shows. The selection follows
a moved or copied partition. The form text and its errors now wrap.

**Tests.** The test build stops itself for the crash tests:
`DISKTOOL_STOP=N:P` sends SIGKILL at point P of chunk N (the journal file
made but empty, data in the journal, chunk in the journal, half written, written, flushed, journal
done; or "tables", or after the tables), `DISKTOOL_SLOW=MS` waits after
each chunk, `DISKTOOL_CHUNK` sets the chunk size and `DISKTOOL_JOURNAL`
the journal. `tests/test_unit` is built with the test build for this.
`make test`: 378 unit checks with 1736 stopped moves of images (each shift
up and down, buffered and not, each point of each chunk, then finish or
back; 4368 with stops in the resume too, with `DISKTOOL_CRASH=all`), 20
show images, 33 ops checks (5 new FILE tests, and a move of raw data on an
image with its checksum), 51 screens (6 new), licence. Root tests in the
test VM: `test_move.sh` (new, 9 tests) moves FFS2, FFS1, FAT, ext2 and
swap in letters, up and down, by less than a chunk and by more, `a` back
onto the label sector, FAT and ext2 in GPT and MBR entries, copies to the
same disk and to another vnd, stops at each kind of point and resumes,
a move on the screen (in tmux), and a new partition with no filesystem
(below); with random data, `fsck`, `fdisk` and
`disklabel` after each queue. `test_crash.sh` (new): 400 runs passed on a raw 16M partition, half of
the shifts less than a chunk and half more, up and down; 320 stops of the
test build at a random point (66 before the journal was made) and 80
`kill -9` from outside, with `DISKTOOL_SLOW=20`; `resume finish` and
`back` in turn, then the place of the partition, its sha256 and no
journal left. The other root tests pass: backends 21, apply 12 (test 12 is
new, below), resize 8, FAT 25.
`test_random.sh` now draws `move` and `copy`, and checks the data of moved
and copied letters. With the final code, seeds 6007, 6008 and 6009
pass, 150 queues each; seed 6006 passes 97 queues, before the newfs
check. Earlier runs found the two faults below.

**A new partition with no filesystem.** The random test found a fault
that `resize` of 0.5.0 has too: `create mbr0 ... fs=none`, then a move or
a resize of it in the same queue. Old data at its start (a FAT32 of an
entry deleted before, in this queue or an earlier one) looked like a
filesystem when Apply read the disk again, larger than the new entry, and
Apply stopped; apply -n had shown an entry with no filesystem. disktool
does not erase the start of a new partition: a delete and a create at the
same start is how a deleted partition comes back. Now a partition that
the queue makes with no filesystem has none until the queue ends, in
apply -n and in Apply: a move copies its blocks with no check, and a
resize changes the tables only. After Apply, `show` can find the old
filesystem there again (`test_move.sh` test 9). A first fix made the
preview show the filesystem that a delete leaves, but it could not know
data left by an earlier queue, so it went.

**An FFS that newfs cannot make.** The random test found a fault of
`create` and `format` since 0.4.0: newfs(8) cannot make an FFS of some
small sizes. Just over a whole number of cylinder groups, the last group
has no room for its inodes, and newfs exits 40 ("inode table does not fit
in cylinder group"), after Apply wrote the tables. `newfs -N` over 128 to
16384 sectors (512 bytes), each 8 sectors: FFS2 fails at 99 sizes, all of
4376 sectors (2.1M) or less, and FFS1 at 52, all of 8344 (4.1M) or less;
over windows just past each 2048 sectors up to 560M, none more. Another
`-i` or `-c` moves the windows but does not end them, and newfs's
layout is too much code to copy. So before the first write, Apply (and
the screen's `y`) runs `newfs -N -O 1|2 -s SIZE` on the disk's `c` for
each new FFS of the queue, which writes nothing, and refuses a size that
fails, with the nearest size in whole megabytes below it that works. When
newfs fails at 8M too, it cannot run there, and Apply goes on to the
newfs itself. apply -n does not run newfs, so it cannot know
(`test_apply.sh` test 12).

**The power-cut test (gate G2).** On the second disk (4G, qcow2) of a test
VM: a 1G FFS2 with 600M of random files moves by 512M (1024 chunks, with
`DISKTOOL_SLOW=100`, or the move ends in some seconds), and the VM stops
hard (powered off by its host) during the move; after the boot, `show` and the screen
refuse to start, `resume` says which part of the disk holds what, and
`resume finish` (or `back`) ends it; then `fsck_ffs -f -n` passes and the
12 files have their sums. Three runs: stops at chunks 393 (finish), 587
(back) and 568 (finish); the user watched the last one. The test VM's
disks have `cache=unsafe`: writes that reached QEMU are kept by the host,
so the test is of a power cut of the system, not of the write cache of a
real disk, which disktool flushes after each chunk and before each write
of the journal.

### Phase 7: a new disk in one step (0.7.0, 6 days)

New MBR or GPT, EFI system partition, OpenBSD partition, the automatic
layout, `newfs` of each partition, `fstab` lines, and optional
`installboot`. Tested by a VM that boots from the new disk.

### Phase 7 results, 2026-12-27

**The operations.** In a FILE, as in the queue of the screen:

| Operation | Keys |
|-----------|------|
| `auto` | `ram`, `fstab` |
| `installboot` | none |

- `auto` fills the OpenBSD area with the automatic layout of the
  installer (`disklabel -A`), and makes an FFS2 on each 4.2BSD letter. It
  makes a new disklabel when there is none. It refuses own letters in the
  area (delete them first) and an area of less than 1M. The steps say
  which of the four layouts it is (10, 4, 2 or 1 partitions) and for how
  much RAM.
- `ram=` gives the RAM of the machine the disk is for, with a unit (`4G`).
  With no `ram=`, the RAM of this machine (`hw.physmem`), as the
  installer does.
- `fstab=` writes the fstab lines of the new system to a new file, a full
  path that is not `/etc/fstab`. Apply refuses a file that is there, or a
  folder that it cannot write, before the first write. With no `fstab=`,
  Apply prints the lines only. The lines are those of the installer: swap
  first, then FFS sorted by mount point; `/` is `rw 1 1`; the others are
  `rw,nodev`, with `nosuid` unless the mount point can hold setuid
  programs (`/usr`, `/usr/local` and others), and `1 2`; the filesystem
  that holds `/usr/local` gets `wxallowed`. Each line has the DUID of the
  new label.
- `installboot` runs installboot(8) after the rest of the queue. On a GPT
  it copies the EFI boot programs of this system to the EFI system
  partition (the GPT entry of that type with the lowest number), which
  needs FAT and a letter. On an MBR it mounts `a` (FFS) on a new folder in
  `/tmp`, runs `installboot -r FOLDER` with `/usr/mdec/biosboot` and
  `/usr/mdec/boot`, and unmounts it; the OpenBSD entry must be active. A
  disk with no table is refused: installboot writes biosboot in sector 0,
  and fdisk(8) and disktool then read its code as MBR entries
  (`test_newdisk.sh` found this).
- `init mbr` and `init gpt` now write the boot code of `/usr/mdec/mbr` in
  sector 0, as `fdisk -i` does (in a GPT it is the protective MBR). `init`
  also runs on an MBR or GPT with no entries; when a GPT becomes an MBR,
  the two GPT headers are cleared.

**The layout.** S3 found that `disklabel -A` prints the layout and writes
nothing, but it reads the tables of the disk itself (`DIOCGPDINFO`), so
it cannot give the layout of a new MBR or GPT in the queue. So
`src/auto.c` is a copy of the rules of `editor.c` (revision 1.428, in 8.0),
with its copyright notice: the four tables, the share of the extra space
by rate, the RAM terms of swap and `/var`, the largest free space for each
partition, the alignment, fsize and bsize, and the letters. `test_auto.sh`
compares it with `disklabel -A` on vnd disks of 24 sizes from 2M to 5.7T,
with an MBR, a GPT, a GPT with an EFI system partition and no table: 91
disks and 535 partitions, the same letters, offsets, sizes, fstypes, fsize,
bsize and mount points. With one rate changed in `auto.c`, it found 8
failures of 8 sizes. vnd has 512-byte sectors only; the unit tests cover
4096-byte sectors. Run it on each new release of OpenBSD.

**The screen.** `n` on a blank disk (or an MBR or GPT with no entries)
opens "a new disk": the table (GPT or MBR), the size of the EFI system
partition (260M, or none), the layout (auto, one FFS partition `a`, or
none: the table only), the RAM and the fstab file (for auto), the mount
point (for one), and installboot (yes or no). It queues the lines above,
all of them or none.

**Tests.** `make test`: 443 unit checks (the layout at many sizes and
RAMs, 4096-byte sectors, the fstab text, what installboot and init need),
20 show images, 33 ops checks, 53 screens (2 new), licence. Root tests in
the test VM: `test_auto.sh` (new, above); `test_newdisk.sh` (new, 5
disks): Apply of a GPT with an EFI system partition, an MBR (the layout
for large disks), and no table, each with the layout, the fstab file and
installboot, then rule 7, the boot code in sector 0, `fsck_ffs -n` on each
FFS, the fstab file against the label, and the files of installboot (the
EFI boot programs; `/boot` on `a` and biosboot at the start of the OpenBSD
partition); an MBR over a GPT clears the GPT headers; an fstab file that
is there, and installboot with no table, are refused before the first
write. The other root tests pass: apply 12, backends 21.

**The random test.** `test_random.sh` with the Phase 7 code found three
faults of the test itself (seed 57867), none of disktool:

- ksh's `RANDOM` gives numbers to each fork(2) from its sequence, so the
  queues changed with the number of programs that the test ran: `-k`,
  which copies the disk before each apply, gave other queues than a run
  without it, and a failure could not be found again with its seed. Now
  the test has its own generator, and a run with `-k` gives the same
  queues as one without it.
- After a restore, the tables of before can show a filesystem that the
  queue wrote over: restore puts back tables, not data. A FAT32 at sector
  2048 had, in its second FAT, the first three entries of a FAT32 that a
  queue had made at sector 4096, and a later `check` stopped on it, as it
  should. Now after any queue that writes a filesystem, the tables of after
  the queue go back, as after a resize or a move.
- As `init` now runs on an MBR or GPT with no entries, the queues from a
  blank disk were `init` lines only. Now the generator goes on with
  operations for the table of the `init`, and it draws `auto` too.

The long runs after that (200 queues each, seeds 57867 and 6006) found two
faults of disktool, both there in 0.6.0, and both now with a test:

- `check e repair=yes` on an ext2 that is not clean stopped before
  e2fsck ran, with "the new ext2 filesystem: not clean": the check read
  the superblock as it reads a new filesystem, which must be clean. Now
  the check looks only at the kind of filesystem; e2fsck gets one that is
  not clean or that has a damaged superblock.
- `format d fs=ext2` and then `resize d size=1M` in one queue: the plan
  did not know the size of the data in the new filesystem, and accepted
  the resize. Apply then stopped after 3 of 5 operations, because a new
  32M ext2 holds 1.0M. Now an ext2 that the queue makes or resizes does
  not get smaller in the same queue, as with FFS.

With the two fixes, both seeds pass: 200 queues each, with `auto` in
some of them. The other root tests pass again: apply 12, backends 21,
auto 91 disks, new disk 5.

**The boot test.** The test VM's third disk (8G) was made a new disk with
the test build, in one queue: init, the EFI system partition (for GPT),
the OpenBSD partition, `auto` with `fstab=`, and `installboot`. Then the
OpenBSD 8.0 `bsd` and `base80.tgz` (checked with signify) went on it, with
`/dev` from MAKEDEV, the fstab file as `/etc/fstab`, and an `rc.local`
that writes `mount` and `swapctl -l` to a file and powers off. The VM
started from that disk only: the MBR disk with BIOS, the GPT disk with
UEFI. Both booted to the end of rc and powered off (in 36 and 44 s); then,
from the VM's own disk, the file showed `/`, `/home` and `/usr` (with
`wxallowed`) of the new disk mounted by the new fstab, and its swap in
use. The layout was the one for medium disks, for 4G of RAM. A real
machine and a USB stick are for gate G3.

**Left for later.** A disk with no table and biosboot in sector 0 (made by
installboot, not by disktool) shows its code as MBR entries, with a
warning, as in fdisk(8).

### Phase 8: softraid (0.8.0, 8 days, optional, D8)

Show softraid volumes and their chunks; create CRYPTO and RAID1 volumes with
`bioctl`; partitions inside a softraid volume as on any disk.

### Phase 8 spikes, 2026-12-27

On the test VM (OpenBSD 8.0), with chunks on vnd devices:

- **S8a, the bio ioctls.** `BIOCLOCATE` of `softraid0`, then `BIOCINQ`,
  `BIOCVOL` and `BIOCDISK`, give each volume (its disk, such as `sd3`, its
  level, status and size in bytes) and each chunk (its status, and its
  device, such as `vnd0a`, in `bd_vendor`). pledge(2) kills a process that
  sends `BIOCLOCATE`, with any promises: as with `DIOCCACHESYNC`, a child
  started before pledge must send them.
- **S8b, the metadata.** Each chunk has the softraid metadata in sector 16
  (packed structures, little-endian): magic `marcCRAM`, version 6, the
  volume UUID at byte 16, the number of chunks at 32, the chunk number at
  36, the level at 52 (1, or 0x43 `C` for CRYPTO), the volume size in
  sectors at 56, the disk of the volume when it was last attached at 112,
  and the start of the data (528) at 148; then one entry of 92 bytes for
  each chunk, from byte 168, with its device at +8 and its status at +88.
  A volume is 528 sectors smaller than its chunk (the smallest chunk, for
  RAID1). disktool can read all of this itself, also in a disk image.
- **S8b, old metadata.** `bioctl -c 1` on chunks that hold the metadata of
  an old volume does not make a new volume: it attaches the old one again,
  with its old data. With `-C force` it makes a new one. `-c C` over the
  metadata of a RAID1 stops with "volume chunk count does not match".
- **S8b, the passphrase.** bioctl asks for it on the terminal (twice for a
  new volume). A wrong one stops with "incorrect key or passphrase". With
  no terminal, and no `-p` or `-s`, bioctl stops ("unable to read
  passphrase"). A file for `-p` must be owned by root.
- **S8c, refusals.** A chunk with fstype 4.2BSD: "invalid metadata format"
  (exit 1). `bioctl -d` of a volume that has a mounted filesystem detaches
  it, with exit 0: the filesystem is gone from the mount table, unmounted
  by force. disktool must refuse it.
- **S8d, old metadata again.** `-C force` does not help when the chunks
  hold the metadata of different old volumes ("not part of the same
  volume"); without `-C`, one chunk with old metadata and one with none
  stop with "not all chunks are of the native metadata format". With the
  metadata (sectors 16 to 79) cleared on each chunk, a new volume is made
  in every case.

### Phase 8 design, 2026-12-27

Taken without a question to the user, as for the earlier phases:

- **Read.** disktool reads the metadata of each partition with fstype RAID
  itself (show, the screen, images, golden tests). A child started before
  pledge answers the bio queries: which volumes are attached, as which
  disk, with which status. A disk that is a volume says so, with its level,
  status and chunks; a chunk says its level, its number, and its volume
  when it is attached.
- **In use.** An attached chunk is in use, as now (rule 4). A chunk that is
  not attached holds data, as a filesystem does: delete, type and format
  are allowed, and the preview says what goes. When the bio query fails on
  a real disk, each RAID partition is in use, as now.
- **Operations**, in the queue of the disk of the first chunk:
  - `softraid a level=raid1 with=sd2:a` and `softraid a level=crypto`:
    `bioctl -C force -c 1|C -l ... softraid0`. Each chunk must have fstype
    RAID (a `create ... fstype=RAID` earlier in the queue counts), be on
    no other volume, and not be in use. Old metadata on a chunk goes:
    disktool clears sectors 16 to 79 of each chunk first (S8d), and the
    preview says so, as a format says which filesystem goes.
  - `attach a [with=sd2:a]`: attaches the volume of the metadata again
    (for CRYPTO, with the passphrase). The chunks must be all the chunks
    of the volume, by its UUID.
  - `detach a`: `bioctl -d` of the volume of chunk `a`. disktool refuses it
    while a partition of the volume is mounted or is swap (S8c).
  - CRYPTO takes `passfile=FILE` (`-p`; owned by root, no access for group
    and others). With no passfile, bioctl asks on the terminal, and Apply
    with no terminal stops before the first write.
- **The new disk.** A volume is a disk: its partitions are a queue of their
  own, as on any disk. After Apply, the screen shows the new volume as one
  more disk. The test build takes a volume when all its chunks are on the
  disks that it takes (rule 8).
- **The screen.** `s` on a partition: the softraid form for a chunk with
  no metadata, attach for a chunk that is not attached, detach for one that
  is.
- **Out of scope:** RAID 0, RAID 5, CONCAT and RAID 1C; key disks (`-k`);
  a new passphrase (`-P`); rebuild and hot spares; a degraded RAID1 with
  one chunk (bioctl needs both); installboot on a volume.

### Phase 8 results, 2026-12-27

**The operations.** In a FILE, as in the queue of the screen:

| Operation | Keys |
|-----------|------|
| `softraid` | `level`, `with`, `passfile` |
| `attach` | `with`, `passfile` |
| `detach` | none |

- `softraid a level=raid1 with=sd2:a` makes a new volume with
  `bioctl -C force -c 1 -l ... softraid0`; `level=crypto` (or `C`) makes a
  CRYPTO volume, and `level=raid1` (or `1`) a RAID 1. `with=` gives the
  other chunks, with commas: a letter of this disk, or `DISK:LETTER`.
  CRYPTO takes one chunk, RAID 1 two to four. Each chunk must have fstype
  RAID (a `create ... fstype=RAID` earlier in the queue counts), be named
  once, not be in use, and have at least 1M after the 528 sectors of the
  metadata. The volume is 528 sectors smaller than its smallest chunk, and
  the steps give its size.
- Old metadata on a chunk goes first: the steps say "clear the old
  softraid metadata of sd2a (RAID 1, chunk 2 of 2)", and Apply writes zeros
  to sectors 16 to 79 of it (S8d). A chunk with no metadata has no such
  step.
- `attach a [with=...]` attaches the volume of the metadata of `a` again
  (`bioctl -c 1|C -l ... softraid0`, no `-C force`). The chunks must be all
  the chunks of the volume: the same UUID, each chunk number once, as many
  as the metadata says. RAID 1 and CRYPTO only.
- `detach a` runs `bioctl -d` of the volume of the attached chunk `a`.
  disktool refuses it while a partition of the volume is mounted or is
  swap ("is in use (sd3a is mounted on /mnt)"), and for a volume that the
  same queue makes. After it, each chunk of the volume on this disk is
  free in the same queue (a `delete a` can follow).
- `passfile=FILE` (`-p`) is for CRYPTO only, and must be a full path.
  With no passfile, bioctl asks for the passphrase on the terminal.

**Apply.** Before the first write, Apply refuses:

- a softraid operation on a disk image (a volume needs the kernel);
- a passfile that is not a regular file, not owned by root, or that the
  group or others can read (bioctl refuses it too, but after the metadata
  has gone);
- CRYPTO with no passfile when there is no terminal (`/dev/tty`);
- a chunk on another disk that the test build does not take (rule 8).

Just before bioctl, disktool reads the other disks of the chunks again
(rule 2). After bioctl, it asks the kernel for the volume and prints it:
"the volume: sd3, a disk of 128496 sectors (RAID 1, online)", or
"detached sd3".

**Read.** disktool reads the metadata of each partition with fstype RAID
itself, also in an image. `show` and the screen say, for each chunk, its
level and number, and its volume disk when it is attached: "in use:
softraid RAID 1 sd3, chunk 1 of 2", "softraid CRYPTO, chunk 1 of 1, not
attached" (an image never says "not attached"), "no softraid metadata",
or what is wrong ("softraid metadata version 5, not 6"). `show -v` adds
the UUID, the volume size and the disk it was last attached as. A disk
that is a volume says so in its header: "softraid RAID 1 volume, online:
chunks vnd0a, vnd1a".

The bio queries go to a child that disktool starts before pledge, over a
socketpair, as for `DIOCCACHESYNC`; the child can open no file (unveil)
and answers one query at a time.

**In use.** Only a chunk of an attached volume is in use. fstype RAID
alone no longer is: a chunk that is not attached can be deleted, given a
new type or formatted, as data that goes. When the bio query fails on a
real disk, each RAID partition is in use, as before.

**The screen.** `s` on a disklabel partition: for an attached chunk, it
queues `detach`; for a chunk with good metadata, it opens the attach form,
with the other chunks of the same volume on the screen filled in; for a
partition with no metadata, or with metadata of another version or
damaged, it opens the form of a new volume (level and other chunks). For
CRYPTO, Apply stops curses, so bioctl asks for the passphrase on the
terminal. After Apply, a new volume is one more disk on the screen ("the
new volume is on the screen (tab): sd3"), and a detached one goes away.

**Tests.**

- Unit tests: 487 checks (447 before): the metadata reader, the notes,
  in use with bio known, unknown and in an image, the parser, and each
  refusal of `softraid`, `attach` and `detach`, also with a chunk on a
  second disk.
- Golden tests: a new image, `softraid.img`, has two chunks of a RAID 1
  volume, a CRYPTO chunk, a RAID partition with no metadata, and metadata
  of version 5 (`mkimg` writes the metadata; each volume gets its own
  UUID). show 21, ops 35 (two new FILEs), screen 60 (seven new screens:
  both forms, a refusal, the steps), licence 37.
- `test_softraid.sh` (root, two vnd disks), 6 tests: a RAID 1 that
  bioctl and disktool show the same way, with an FFS made by disktool on
  the volume; delete and detach refused while in use; detach and attach
  with the files kept; CRYPTO with a passfile over old metadata, a wrong
  passphrase, a passfile that others can read; chunks with the metadata of
  two old volumes (S8d); CRYPTO with no terminal.
- The other root tests that the changes reach pass: apply 12, backends 22
  (now with `softraid.img`), crash 400 runs (resume starts the child too),
  new disk 5.
- On the screen, by hand in tmux on two vnd disks: a RAID 1 with `s`, Apply,
  the new volume as a tab, `s` on the chunk to detach it, the tab gone; and
  CRYPTO with no passfile, where bioctl asked for the passphrase twice on
  the terminal.

**Found in the phase.** `s` on a chunk with version 5 metadata opened the
attach form, which can only fail: now such a chunk gets the form of a new
volume, which clears the old metadata. The golden image gave each volume
the same UUID, so the attach form filled in chunks of other volumes; real
volumes have their own UUIDs, and so has the image now. The backends test
compares an image with a vnd of it: there a chunk says "not attached", as
it must; the test leaves those words out of the comparison.

**Left for later.** The steps of a softraid operation on an image show
the chunks as `softraid.img:a`, which bioctl cannot take; Apply refuses
them, so the steps are for the preview only. Out of scope, as in the
design: RAID 0, RAID 5, CONCAT and RAID 1C, key disks, a new passphrase,
rebuild and hot spares, and installboot on a volume.

### Phase 9: documentation and 1.0.0 (5 days)

README, man page, fish completions, `docs/development.md`, and the writing
rules tests.

Gate G3: the user runs disktool on a USB stick and on a VM disk, with every
operation at least once, and accepts the result. Then 1.0.0.

### Phase 9 results, 2026-12-28

Taken without a question to the user, as for the earlier phases: this
release is 0.9.0, with all that the plan gives for 1.0.0. 1.0.0 is the
same code after gate G3, which only the user can run.

**The manual.** `disktool.8`, in section 8 (the program is in
`/usr/local/sbin` and needs root for real disks), in mdoc. It has the
commands and options, the keys of the screen, every operation with its
keys, what Apply does before the first write and before each operation,
moves and resume, the environment, the files, the exit status, examples
and caveats. Its prose has 1692 words (limit 2000), and `mandoc -T lint`
finds nothing.

**The README.** Rewritten to the writing rules: short sentences, two
install steps, and tables of the commands, the keys, the operations, and
what each filesystem can do. The details are in the manual.

**docs/writing.md.** The rules of ntpgeo, dhcptool and unboundtool, with a
glossary of disktool's 28 terms and four retired words: "partition table"
(table), "volume name" (label), "file system" (filesystem) and "slice"
(partition).

**One word, one meaning, in the messages.** Three words had two meanings:

- "chunk" was a softraid chunk (bioctl's word) and 1M of a move. The move
  now writes "pieces": the steps, the progress lines, resume and its
  question. The journal file keeps its keys.
- "volume" was a softraid volume and the name in a FAT or ext2
  filesystem. That name is now the "label", as the key `label=` already
  said: the notes, the info box and the forms.
- "partition table" and "table" both named the MBR or GPT; now "table"
  (`no table` in show and on the screen).

The golden files changed in these words only (38 files), and three root
tests that looked for "no partition table" look for ", no table".

**docs/development.md.** The make targets, each source file, the eight
rules and where the code holds them, Apply, moves and the journal, the two
helper children, the test build and its environment, each test, and the
steps for a new operation.

**fish.** `disktool.fish`: the commands, the options of each one (from the
getopt strings of `src/main.c`), the disks from `hw.disknames` (as
disktool lists them, without cd, rd and fd), FILE after the disk of
apply, the backups for restore, and finish or back for resume.
`make install` puts it in `/usr/local/share/fish/vendor_completions.d`,
and the manual in `/usr/local/man/man8`.

**Tests.**

- `tests/test_docs.sh`: sentences of the README (25 words) and its steps
  (one sentence of 20 words), the manual as mandoc renders it (25 words a
  sentence, 2000 words), mandoc lint, every command in the README and the
  manual, every operation of `src/ops.c` in both, every key of the
  screen's help in the manual, named files and links, UK spelling (also in
  the messages), retired words (also in the messages), and the limits.
- `tests/test_fish.sh`: the file's getopt strings against `src/main.c`,
  the letters it completes, the commands; with fish, 25 command lines
  with a `sysctl` of the test that names the disks. fish 4.9.3 is now on
  the test VM.
- `tests/test_licence.sh` covers the awk and fish files too: 44 files.
- 15 faults put in by hand (an operation, a command or a key left out of
  the README or the manual, a retired word in the README and in a message,
  a long sentence in the README and the manual, two sentences in a step,
  an American spelling, a broken link, a wrong getopt string, an option, a
  command and the disks left out of the fish file): each test fails, for
  the right reason.
- `make test`: unit 487, show 21, ops 35, screen 60, fish 25, documents,
  licence 44.
- Root tests that the changed messages and greps reach: backends 22,
  new disk 5, apply 12, move 9 (with e2fsprogs). `make install` with
  `DESTDIR` installs the program, the manual and the fish file.

**Left for gate G3.** The user runs disktool on a USB stick and on a VM
disk, with every operation at least once. Then 1.0.0.

### Gate G3 results, 2026-12-28

The test VM got a new disk of 8G, and a USB stick of 8G came to it from
its Proxmox node by USB passthrough. A checklist page had 25 steps, each
with a tick and a note. Every operation ran at least once, with the
normal build in `/usr/local`: on the screen at 80 x 24, and with `apply`
from a FILE. The user accepted the result on 2026-12-28.

**The VM disk.** `init gpt` and the OpenBSD partition. Six partitions:
FFS2, ext2, FAT32, swap, and two for softraid. Data on three of them.
Mount, flags and type. Grow of the FFS (growfs) and shrink of the ext2
(resize2fs). Format, and check with repair. A move of +64M. A RAID 1
volume with an MBR and an FFS in it, then detach and attach. Delete,
then restore. `w` saved a queue, and `apply` wrote it from the FILE. A
move of -32M, stopped with `kill -9` two times: `resume back`, then
`resume finish`. Last, the disk grew from 8G to 12G: `r` on the disk row,
and `area`. After each step that touched data, the sums of the files
were the same.

**The USB stick.** `delete` of its FAT32 entry. The form of a new disk:
GPT, an EFI system partition of 260M, the automatic layout, an fstab
file and installboot. `bsd.rd` on a, then `copy` of a to the VM disk,
with the same sum. A UEFI VM (OVMF) started from the stick by USB
passthrough: the boot loader of the EFI system partition, `boot> bsd.rd`,
and the first question of the installer. The user chose a VM for this
step, so the firmware of a real PC is not tested.

**Faults found and fixed before 1.0.0.** Each has a test that fails on
the code of 0.9.0.

- On the screen, Apply of installboot stopped before the first write:
  "installboot: /usr/sbin/installboot: Permission denied". The screen
  unveils installboot with "x", and the checks of Apply run after that
  unveil. access(2) fails on a path that is "x" only. `disktool apply`
  runs its checks before its unveil, so its tests passed. The screen now
  unveils installboot with "rx". Test: section 6 of `test_newdisk.sh`,
  `n` and Apply on the screen, on a vnd.
- The same cause, for an fstab file in the current folder. The screen
  unveils the current folder with "wc" for `w`, so access(2) cannot see
  the folder. The form of a new disk now refuses an fstab file that is
  not in `/tmp`, and says why. The manual says so too. The screen still
  cannot read the current folder. Test: `tui-blank-fstab-error`.
- The copy form kept the letter of the first disk when the disk changed:
  f, which the other disk used (the check refused it). The form now
  offers the first free letter of the disk that you choose, and shows it
  before it queues. Test: `tui-copy-other-disk`.
- "the superblock shows a ffs2 filesystem" (and "a ext2") is now "the
  superblock shows ffs2". Test: section 1 of `test_newdisk.sh`.

**Found, for after 1.0.0.** These are in section 11.

**Checklist text that was wrong.** Four steps expected what disktool
rightly does not do: a disklabel before the first letter, the journal
before each piece of a long move, `area` after `r`, and a move of a with
no free space after it.

**A base tool fact.** On a GPT with an EFI system partition, installboot
fills only that partition: no `/boot` on a and no biosboot. Such a disk
starts by UEFI only, as the manual says ("UEFI on a GPT, BIOS on an
MBR").

**Tests.** `make test`: unit 487, show 21, ops 35, screen 62, fish 25,
documents, licence 44. Root: new disk 6 (with the screen).

**1.0.0.** The same code as 0.9.0, with the four fixes above and the
version.


### Phase 10: closer to GParted (1.1.0, 11 days)

Five things that GParted does and disktool 1.0.0 does not. The user chose
them on 2026-12-28, from a comparison with GParted:

1. **Refresh:** read the disks again, with no new start.
2. **Progress:** a progress line while a base tool runs.
3. **Relabel:** a new label for a FAT or ext2 filesystem, with no format.
4. **New DUID:** a new disklabel UID for a disk.
5. **Mount and unmount now:** mount and unmount a filesystem, and swap on
   and off, from the screen.

The eight rules stay as they are. Rule 1 (nothing written before Apply)
holds for 3 and 4, which are operations in the queue. 5 writes no disk: it
changes what the running system uses, so it is an action of the screen
and not an operation, as decision D16 says. 1 and 2 write nothing.

#### Refresh

**What you see.** A key reads every disk on the screen again, as the
screen does after Apply. The bar, the table, Used and Free, the notes and
"in use" are new. The status line says "read the disks again".

**The queue.** A queue that is not empty stays. disktool checks each of
its operations again, in order, against the disk as it is now, as Apply
does before each operation. The first operation that fails goes, with
all the operations after it. The status line says which one went first,
and why. Before a refresh that drops an operation, disktool asks (D18).

**New and missing disks.** The screen shows the disks that it opened at
the start. The flusher child and the bio child opened them before pledge,
and a new disk cannot join them under pledge. So a refresh reads
`hw.disknames` too, and says "sd4 is new: start disktool again to see
it". A disk that cannot be read now (a USB stick that was pulled out)
keeps its tab, which says "cannot be read" and the reason, and Apply
refuses its queue.

**Images.** An image is read again from its file.

**Also after.** The screen refreshes by itself after mount and unmount
(see "Mount and unmount now"). After Apply it reads the disks again, as now.

**Code.** `src/tui.c`: the key, the question, and the replay of the queue
(the code of undo, which makes the preview again from the queue). The read
is the one that the screen does at the start and after Apply.

**Tests.** Screens: a refresh of an image that a test changes under the
screen (a partition added with `disktool apply` from a second shell), with
an empty queue and with a queue whose second operation no longer fits.
Unit: the replay cuts the queue at the first operation that fails.

#### Progress

**What you see.** While Apply runs a base tool, the last line of the
terminal shows what runs and for how long:

    newfs_msdos /dev/rsd4i: 1m 20s

When a tool says how far it is (spike P1), the line shows that too:

    resize2fs /dev/sd3d: pass 2, 45%, 40s

The line goes when the tool ends. The tool's own output stays as now,
indented, above the line. A move and a copy keep their "moved: N of M
pieces" lines.

**When.** Only when the output of disktool is a terminal, and only for a
tool that runs for more than 2 seconds. When the output is a file or a
pipe (`disktool apply ... >log`, the golden tests), the output is the
same as in 1.0.0.

**How.** `run()` in `src/exec.c` gives the tool a pipe in place of the
terminal for its output. disktool reads the pipe with poll(2), prints
each line of the tool, and writes the progress line again each second,
with `\r` and blanks over the rest of the old line. The exit status and
the "exits N" messages stay as they are.

**Which tools.** Spike P1 finds out, for each tool, what it can tell:

| Tool | What it may give |
|---|---|
| `newfs` | the backup superblock list, one per cylinder group, as it writes them: groups done of the total |
| `fsck_ffs` | the phase, and a percentage on SIGINFO |
| `e2fsck` | `-C 0`: a percentage |
| `resize2fs` | `-p`: a percentage for each pass |
| `newfs_msdos`, `newfs_ext2fs`, `growfs`, `bioctl`, `installboot` | nothing: the time only |

A tool that gives nothing shows the time only. disktool does not guess a
percentage from sizes.

**Code.** `run()` and its callers in `src/exec.c`; one parser for each
tool that P1 shows can give a figure.

**Tests.** Unit: each parser on lines saved from the real tools in P1.
A test with a script that stands in for a slow tool (prints a line, sleeps
3 s, prints a line, exits 0): under `script(1)`, so that stdout is a
terminal, the progress line shows and goes; with stdout to a file, the
output is byte for byte as in 1.0.0. The golden tests stay as they are.

#### Relabel

**What you see.** A key on a FAT or ext2 partition opens a form with the
label field, filled in with the label now. Enter queues it. The preview
shows the new label in the info box.

**The operation.** `relabel LETTER label=NAME`, and for an entry
`relabel gpt0 label=NAME`. The rules of `label=` in `format` and `create`
hold: 11 characters for FAT, 16 for ext2, ASCII only. An empty label
clears it.

**Checks before Apply.** The partition holds FAT or ext2 (a `format`
earlier in the queue counts). It is not in use (rule 4): FAT and ext2 that
are mounted are refused, as for `format`. The tool is there (D17).

**Apply.** In this order:

1. Save the sectors that hold the label in the backup folder (spike P2
   shows which: for FAT the boot sector, its copy, and the root folder
   entry; for ext2 the first superblock).
2. Run the tool on the block device (S1: `e2label` damaged a superblock
   on the raw device): `fatlabel /dev/sd3e NAME` or
   `e2label /dev/sd3d NAME`.
3. Read the label back with disktool's own code (`src/fsinfo.c`, which
   already shows it), and stop with an error when it is not NAME.
4. Check the filesystem with `fsck_msdos -n` or `e2fsck -f -n`, as after
   a format.

`disktool restore` puts the saved sectors back, as it puts back the
tables.

**Code.** `src/ops.c` (the operation, its keys and checks), `src/exec.c`
(the steps), `src/tui.c` (the key and the form), `src/main.c` (unveil of
the tools, which are in `/usr/local/sbin`).

**Tests.** FILE tests: `relabel` of FAT16, FAT32 and ext2, a label too
long, a filesystem that takes no label (FFS, swap), a mounted one, and a
`format` then `relabel` in one queue. Screens: the form and the preview.
Root test on vnd: relabel each kind, then compare the label with
`fatlabel` and `e2label`, check the filesystem, and check that the sums of
its files are the same; restore puts the old label back.

#### New DUID

**What you see.** `t` on the disk row (today it says "select a partition
to change") opens a form: the DUID now, and a new one that disktool makes at random,
which you can change. Enter queues it. The header shows the new DUID in
the preview.

**The operation.** `duid new` or `duid 0a1b2c3d4e5f6071` (16 hex digits).
In the queue of a disk with a disklabel.

**Checks before Apply.** The DUID is not 0, and no other disk on the
system has it (from `hw.disknames`). No partition of the disk is in use
(D19). The test build takes it only on its own disks (rule 8).

**Apply.**

1. Save the tables, as before each write.
2. Write the disklabel with the new DUID (own code, D5), and read it back.
3. In `/etc/fstab`, each line that names a partition of this disk as
   `OLDDUID.x` now says `NEWDUID.x`. The old fstab is in the backup, as for
   `mount`. With `duid new fstab=no`, fstab stays, and the steps say which lines
   now name no disk.

`duid new` takes its value from arc4random(3) when it is queued, so the
steps and the preview show the value that Apply writes.

**Not in scope.** The GPT disk GUID and the GUIDs of the entries stay.
GParted's "new UUID" of a filesystem is a different thing: FFS has no
UUID, and for FAT and ext2 it is a later step.

**Code.** `src/ops.c`, `src/label.c` (the DUID field; the write is the
one that every label change uses), `src/exec.c` (the fstab lines, with
the code of `mount`), `src/tui.c` (`t` on the disk row).

**Tests.** Unit: the random value is not 0 and not a DUID of another disk;
the fstab rewrite changes only the lines of this disk (a fixture with
lines of two disks, comments and device paths). FILE tests: `duid new`,
a typed DUID, a bad one, a disk in use. Root test on vnd: `disklabel`
shows the new DUID, the fstab of the test (`DISKTOOL_FSTAB`) has the new
lines, and restore puts the old DUID back.

#### Mount and unmount now

**What you see.** A key on a partition with a filesystem, or on swap:

- **Not mounted:** a form with the mount point (from `/etc/fstab` when it
  has a line, else empty) and a choice "read-only: no / yes". Enter runs
  `mount` at once. A swap partition asks "swap on?".
- **Mounted:** "Unmount /g3a?". `y` runs `umount` at once. Swap in use
  asks "swap off?".

After each, the screen reads the disks again (Refresh), and the status line
shows the result, or the error of the tool in full.

**An action, not an operation (D16).** Mount and unmount write no table
and no filesystem data, and the rest of the queue depends on what is in
use. So disktool runs them at once, as GParted does, and only when the
queue of that disk is empty. With a queue, the status line says "apply or
undo the queue of sd3 first".

**The commands.**

| Action | Command |
|---|---|
| mount FFS | `mount [-r] /dev/sd3a /g3a` |
| mount ext2 | `mount -t ext2fs [-r] /dev/sd3d /mnt/d` |
| mount FAT | `mount -t msdos [-r] /dev/sd3e /mnt/e` |
| unmount | `umount /g3a` (never `-f`) |
| swap on | `swapctl -a /dev/sd3b` |
| swap off | `swapctl -d /dev/sd3b` |

The mount point must be a folder that exists. disktool makes no folder
here: the error of `mount` says so, and `m` (the fstab line, which makes
the folder at Apply) is the way to keep one.

**Refused, with a reason.**

- Unmount of `/`, `/usr` and `/var`: the system needs them to run.
- An FFS that is not clean, for a mount read and write: "check it first
  (c)". The kernel refuses it too, with a message that says less.
- A partition that the kernel does not show as a letter (a letter that
  only disktool's preview has).
- The test build: a disk that is not on its list (rule 8).

**Busy.** `umount` refuses a filesystem that a process uses. disktool
shows its message ("Device busy"), and does not try again.

**pledge and unveil.** The screen already has `proc exec`, and `/sbin` is
unveiled with "x": `mount`, `umount` and `swapctl` are there. The tools
run with no pledge and no unveil of disktool's (both end at exec).

**Code.** `src/tui.c` (the key, the forms, the refresh), `src/exec.c`
(the commands, with `run()`).

**Tests.** Screens: the forms, and the refusals (a queue that is not
empty, `/`). Root test with the screen in tmux, on vnd: mount an FFS and
see "in use: mounted"; unmount it; a busy unmount (a shell with its
current folder there) shows "Device busy"; swap on and off; a FAT and an
ext2 mounted read-only.

#### Spikes

On the test VM, on vnd, before the code:

- **P0, mount from the screen:** `mount`, `umount` and `swapctl` started
  by a process with the screen's pledge and unveil; their exit codes and
  messages for a busy filesystem, a missing folder, an FFS that is not
  clean, and a FAT or ext2 mounted twice.
- **P1, progress:** what each tool in Progress prints, and when, through a
  pipe: lines saved for the unit tests. Does `fsck_ffs` answer SIGINFO
  through a pipe? Does `newfs` write its backup list as it goes, or at
  the end?
- **P2, labels:** `fatlabel` and `e2label` (from dosfstools and
  e2fsprogs) on FAT16, FAT32 and ext2 made by the base tools: which
  sectors change (a compare of the partition before and after), the
  exit codes, the label limits, and what each does on a mounted
  filesystem.
- **P3, DUID:** a disklabel write with a new DUID on vnd: `disklabel`,
  `hw.disknames` and the kernel's view after it; what a softraid volume
  does with a new DUID of its chunk's disk.

Gate: each spike passed, or this plan changes to match.

#### Spike results, 2026-12-29

On the test VM (OpenBSD 8.0), on vnd, with dosfstools 4.1 and e2fsprogs
1.47.3. Each spike passed; three points change the plan, as the last
lines say.

**P0, mount from the screen.** `mount`, `umount` and `swapctl`, started
by a process with the screen's pledge and unveil, work: both end at exec.
Their messages, which the status line shows as they are:

| Case | Exit | Message |
|---|---|---|
| unmount, a process in the folder | 1 | `umount: /g3a: Device busy` |
| mount to a folder that is not there | 1 | `mount: realpath /x: No such file or directory` |
| a filesystem mounted twice | 1 | `mount_ffs: /dev/vnd3a on /m2: Device busy` |
| FFS mounted as msdos | 1 | `mount_msdos: ...: not an MSDOS filesystem` |
| FFS not clean, read and write | 1 | `filesystem must be mounted read-only; you may need to run fsck` |
| FFS not clean, read-only | 0 | |
| swap on twice | 0 | |
| swap off when it is off | 1 | `swapctl: /dev/sd1b: Device not configured` |
| swap on vnd | 1 | `Operation not supported` |

**P1, progress.** Through a pipe:

| Tool | What it prints, and when | The progress line |
|---|---|---|
| `newfs` | "16 cylinder groups", then one backup superblock for each group as it writes it | groups done of the total |
| `newfs_ext2fs` | "using 24 block groups", then one backup for each group | groups done of the total |
| `e2fsck -C 0` | a bar with a percentage, redrawn with `\r` | the percentage |
| `resize2fs -p` | "Begin pass N (max = M)", then 40 X for each pass | the pass and its percentage |
| `fsck_ffs` | "Phase N" at the start of each of 5 phases | the phase, of 5 |
| `growfs` | the backups of the new groups, with no total | the time only |
| `newfs_msdos` | nothing until the end (6.4 s for 3G on vnd) | the time only |

SIGINFO to `fsck_ffs` gave nothing on an empty filesystem; the phase lines
are enough.

**P2, labels.** `fatlabel` changes sectors 0 and 301 of a FAT16 (the boot
sector and the entry in the root folder), and sectors 0, 2 and 1230 of a
FAT32 (not the copy of the boot sector in sector 6). `e2label` changes
sector 2 only (the first superblock; the 37 backups stay). `fsck_msdos -n`
and `e2fsck -f -n` pass after each change. `fatlabel` refuses 12
characters (exit 1) and takes lower case with a warning; `e2label` cuts
a label at 16 characters with exit 0, so disktool checks the length
first. Both refuse a mounted filesystem ("Device busy").

**P3, DUID.** A label write with a new DUID is in `hw.disknames` at once.
The kernel takes it while a partition is mounted, and the mount stays (D19
refuses it all the same). A softraid volume on chunks of the disk attaches
again after the change. `disklabel -R` does not keep a DUID in its input:
it makes a random one, so the test compares with what disktool wrote.

**What changes.**

- Relabel saves sectors 0 to 7 of the partition (the FAT boot sector and
  sector 2, the ext2 superblock) and, for FAT, the sectors of the root
  folder that hold the label entry.
- The swap part of the root test needs a swap partition on a test disk of
  the VM (vnd cannot be swap): it runs when `SWAP=sd1b` is set.
- Mount of an FFS that is not clean offers read-only, as the kernel takes
  that.

#### Decisions

Taken by the user on 2026-12-29: every proposal. They are in section 12
too.

| # | Decision | Taken | Other choices |
|---|---|---|---|
| D16 | Mount and unmount | an action of the screen, at once, only with an empty queue | operations in the queue (`mount-now`, `unmount`), with a FILE form |
| D17 | Relabel tools | `fatlabel` and `e2label` from the ports when installed (as D4 says); refused with "install dosfstools" or "install e2fsprogs" when not | own code that writes the label (FAT boot sector and root folder; ext2 superblock): works on a bare install, but goes against rule 6 |
| D18 | Refresh with a queue | the queue stays, checked again; ask before an operation goes | refuse a refresh while a queue is not empty |
| D19 | New DUID on a disk in use | refused | allowed, with the fstab lines changed |
| D20 | Keys | refresh `ctrl-r`; relabel `e`; mount and unmount `o`; new DUID `t` on the disk row | `R`, `L` and `M` (capitals, which disktool does not use yet); `i` for the DUID, as `disklabel -E` (but `i` is the info box) |

#### Order of work

1. Spikes P0 to P3, and the decisions (1 day).
2. Refresh (1.5 days): mount and unmount use it.
3. Progress (2 days).
4. Relabel (1.5 days).
5. New DUID (1.5 days).
6. Mount and unmount (2 days).
7. The manual, the README, the help of the screen, `docs/development.md`,
   the fish file (the new operations), and the glossary (1.5 days).

Each step is its own commit, with its tests; `make test` and the root
tests that the step reaches pass on the test VM before the next step.

#### Phase 10 results, 2026-12-29

The seven steps are done, each a commit with its tests:

| Step | What | Tests |
|---|---|---|
| 1 | Spikes P0 to P3 (bf90933) | the results above |
| 2 | Refresh (`ctrl-r`): the queues replayed, a question before an operation goes, a disk that cannot be read shown as it was | unit `test_queue_replay`; screen section 11 |
| 3 | Progress: a pipe and poll(2); `e2fsck -C 0` and `resize2fs -p` on a terminal only; output to a file unchanged | `test_progress.sh`; unit `test_progress`; screen section 15 |
| 4 | Relabel (`e`, operation `relabel`): `fatlabel` or `e2label`, the label read back, a check; the label sectors in the backup | unit; 8 FILEs in `tests/ops`; screen section 12; root `test_relabel.sh` 4/4 |
| 5 | New DUID (`t` on the disk row, operation `duid`): fstab lines changed; refused in use | unit; 5 FILEs; screen section 13; root `test_duid.sh` 4/4 |
| 6 | Mount and unmount now (`o`): mount, unmount (never `-f`), swap on and off, refused with a queue; never `/`, `/usr`, `/var` | unit `test_now`; screen section 14; root `test_mount.sh` 5/5 |
| 7 | The manual, the README, the help, `docs/development.md` and the glossary; the fish file has no operations, so it stays | `test_docs.sh` |

Found on the way:

- The pledge of the screen does not allow the `hw.disknames` sysctl (the
  process was killed). The screen runs `sysctl -n hw.disknames` instead.
- Apply has no "tty" pledge, so the progress line is 79 characters wide.
- `fatlabel` has no option to clear a label; an empty name does it, and
  for `e2label` too.

`make test` passes on the test VM (unit 545, show 21, ops 48, progress 2,
screen 81, screenshots 6, fish 25, docs, licence). `test_apply.sh` and
`test_newdisk.sh` pass again after the changes to Apply.

Changes from the user's trial of the screen, 2026-12-29:

- The disk row and the label row leave Type blank: Type is the type of
  a partition. Notes says the table: "MBR", "new GPT", "GPT, empty", "no
  table", "disklabel".
- "on data in use" names what it is on: "overlaps /cache" (the mount
  point, swap b, softraid sd4, or the letter when the name does not
  fit). The status line says what a write does.
- `n` on a blank disk does not guess what the disk is for. It asks
  first, data or boot, with no default. Data: one FFS partition, no EFI
  system partition, no installboot. Boot: as before. The user's words:
  the tool asks, and makes no assumptions.

#### Gate G4

The user runs the five on the test VM: a refresh after a change in a
second shell, a format with its progress line, a relabel of FAT and of
ext2, a new DUID with the fstab lines, and a mount, a busy unmount, an
unmount and swap off and on. Then 1.1.0.

**Result, 2026-12-29.** The user used the Phase 10 screen on a real
system, and the changes above came from that trial. The user then chose
to release 1.1.0.

#### Risks

| Risk | What we do |
|---|---|
| A pipe changes how a tool behaves (buffered output, no terminal) | P1 runs each tool through a pipe; with no terminal, the output stays as in 1.0.0 |
| The fstab change of a new DUID is wrong, and a disk is not mounted at the next start | D19 keeps disks in use out; the old fstab is in the backup; a unit test with lines of two disks |
| `fatlabel` or `e2label` damages a filesystem | the block device only; the label sectors saved first; a check after; the sums of the files in the root test |
| Mount of a damaged filesystem panics the kernel | FFS that is not clean is refused; P0 tries a damaged ext2 and FAT on vnd, read-only first |

### Phases 11 to 15: the remaining items (planned 2026-12-29)

After Phase 10 and the user's trial of the screen, these items are left:
the ones raised in that trial, the list in section 11, and plugged-in
disks, which the user asked for on 2026-12-29. They go in five phases,
each a release, in this order (D34).

| Phase | Version | What | Days |
|---|---|---|---|
| 11 | 1.2.0 | Plugged-in disks; remove a table; four small fixes | 5 |
| 12 | 1.3.0 | A new UUID for ext2, a new volume ID for FAT | 2 |
| 13 | 1.4.0 | Find lost partitions | 8 |
| 14 | 1.5.0 | Move the OpenBSD partition with all its letters (D6) | 8 |
| 15 | 1.6.0 | Extended and logical MBR entries (optional) | 6 |

Two items are not phases of disktool: a test on a real arm64 board, and
a `disktool apply` step in vmtool and netboot. They are at the end.

The eight rules stay as they are. As in Phase 10, each step is its own
commit with its tests, and `make test` and the root tests that the step
reaches pass on the test VM before the next step.

Taken by the user on 2026-12-29 (in section 12 too):

- **D21:** a disk that is plugged in opens its own tab at once, with a
  notice in a pop-up window that says what happened.
- **D22:** the manual has no word limit. The limit of 25 words in a
  sentence stays.

#### Facts checked on 2026-12-29

On the test VM (OpenBSD 8.0, e2fsprogs 1.47.3, dosfstools 4.1):

- `mke2fs -t ext3` and `mke2fs -t ext4` make the filesystems.
- The kernel mounts ext3 read-only and read-write. It does not use the
  journal; `e2fsck -f -n` passes after a write.
- The kernel refuses ext4, read-only too, with "specified device does
  not match mounted device".
- `tune2fs -U random` gives an ext4 image a new UUID.
- So OpenBSD does not support ext3 or ext4: it mounts an ext3 as an
  ext2, with no journal. disktool makes, checks, resizes and mounts
  neither of them (D35, the user's choice on 2026-12-29).
- `fatlabel` of dosfstools 4.1 has no option for the volume ID (the
  serial number of a FAT filesystem). The port mtools 4.0.50 has
  `mlabel -n`, which gives a new one.
- `/dev/hotplug` is root's only, and only one process can open it:
  `hotplugd(8)` takes it when it runs. `hw.disknames` changes when a disk
  attaches or detaches, with the DUID of each disk.
- The move engine (`move.c`) copies a range of sectors in pieces, with a
  journal. It does not care what the range holds.
- A VM does not see a USB device that is added while it runs (gate G3).
  The test of a real stick is on a real machine.

### Phase 11: plugged-in disks and small fixes (1.2.0, 5 days)

#### Plugged-in disks

**What you see.** Within 2 seconds of a plug, the disk has a new tab, and
the screen shows it (D24). A pop-up window on top says what happened:

```
┌ new disk ─────────────────────────────────────────┐
│ sd3 was plugged in: SanDisk Cruzer Blade, 14.9G,   │
│   a GPT with 1 entry.                              │
│ It has its own tab now. Nothing is written to it.  │
└──────────────────────────────────── enter: close ──┘
```

- The words say what kind of change it was: "was plugged in" for a disk
  such as a USB stick, "was attached" for a vnd(4) disk, and "softraid
  volume sd4 was attached" for a volume.
- Two disks at the same time: one pop-up names both.
- A disk that goes away, with an empty queue: its tab closes, and the
  pop-up says "sd3 was unplugged: its tab is closed".
- A disk that goes away with a queue: the tab stays, marked
  "unplugged" in the header and in red on the status line. The queue
  stays. Apply refuses it: "no Apply: sd3 is unplugged". The pop-up says
  so.
- The same disk back (the same DUID): disktool reads it again and checks
  its queue again, as a refresh does (D18). The pop-up says "sd3 is
  back".
- A different disk under the name of an unplugged disk with a queue:
  the pop-up asks before the old queue goes (D26).
- While a form or another pop-up is open, the notice waits until it
  closes. During Apply the screen is not shown; after Apply it reads
  the disks again, as now.
- With disks named on the command line, or with `-f`, a plug opens no
  tab (D25): you asked for those disks only.

**How.**

- A helper process, forked before the pledge, as the flusher and the bio
  helper are: it reads `hw.disknames` every 2 seconds and writes the
  list to a pipe when it changes (D23). Spike H0 finds the smallest
  pledge that lets it read the sysctl.
- The screen waits for a key with a timeout of 250 ms and reads the
  pipe between keys, in its main loop only.
- The list is compared by name and DUID with the one the screen knows
  (`known[]` from Phase 10). New disks are read with `read_disk()`, as
  at the start. CD, RAM and floppy disks stay out, as now.
- The name of the device in the notice (such as "SanDisk Cruzer Blade")
  comes from where H0 finds it: the label the kernel makes, or the
  SCSI inquiry. With none, the notice gives the size and the table only.

**What changes.** A new source file, watch.c (the helper, and the comparison of
two lists); `src/main.c` (the fork before the pledge); `src/tui.c` (the
timeout, tabs that come and go, the pop-up, "unplugged"); `src/disktool.h`.

**Tests.**

- Unit: the comparison of two lists (new, gone, same name with a new
  DUID, a disk with no DUID yet).
- Root, a new test_hotplug.sh: the screen in tmux(1), and
  `vnconfig` attaches and detaches vnd disks under it. It checks the
  pop-up, the new tab, the tab that closes, a queue on a disk that goes,
  the same disk back, and a different disk under the same name.
- Gate G5: a real USB stick, on a real machine.

#### Remove a table (`init none`)

**What you see.** `d` on the disk row of an MBR or GPT with no entries
asks "delete the MBR of sd2? The disk then has no table". Yes queues
`init none`. The preview shows "no table".

**Rules (D27).** Only a table with no entries, and no disklabel on the
disk. Apply saves the sectors first: sector 0, and for a GPT the primary
header and entries, and the backup at the end. Then it writes zeros over
them and reads them back.

**Tests.** Unit; FILE tests `init-none-mbr`, `init-none-gpt` and
`refuse-init-none-entries`; a screen section; a case in
`test_apply.sh` with `restore`.

#### The note of a new OpenBSD partition

The Notes column says "new, disklabel" (14 characters) instead of
"new", and the status line says "queued: new; holds the disklabel". It
tells that the letters under it are in that partition. Golden screens
change.

#### The start of a new ext2 or FAT partition

From gate G3. ext2 and FAT write in the first sectors of their
partition. A new letter at the start of the OpenBSD area lies on the
disklabel (the sector after the start), and Apply refuses it, rightly.
The form gives that start all the same.

The change: the start field of the form is empty by default. `create`
with no `at=` puts FFS and swap on the first 1M boundary, as now, and
ext2 and FAT on the first 1M boundary after the disklabel. The preview
shows the start.

As built: when the field is empty, the form puts that start in the queue
line as `at=`, in the free space that is selected. A line with no `at=`
takes the first free space where the size fits, which is not always the
selected one. `copy` with no `at=` steps over the disklabel too.

**Tests.** Unit (the place of each filesystem); FILE test
`create-ext2-area-start`; the golden screen of the form.

#### A "read back" line from `restore`

From gate G3. `restore` reads each range back already; now it prints
"read back: the tables are as written", or the range that differs, as
Apply does. `test_apply.sh` checks the line.

#### The manual (D22)

`tests/test_docs.sh` and `docs/writing.md` lose the limit of 2000 words.
The entries that were cut short for it get their full text back: `n`
(data and boot), `o` and the list of keys.

#### Spike H0 (0.5 day)

- Which pledge lets a process read `hw.disknames`; the cost of a read
  every 2 seconds.
- Where the name of a USB disk is: the label that the kernel makes
  (`disklabel` shows it for a disk with no label), or the SCSI inquiry.
- What `hw.disknames` shows for a blank stick (no DUID) and for a stick
  with a disklabel, and how long after the plug.
- The last two need a real stick: the user plugs one into a machine
  while a read-only script prints `hw.disknames`.

**Results, 2026-12-29 (test VM, vnd disks).**

- No pledge lets a process read `hw.disknames`: with "stdio", with
  "stdio disklabel" and with "stdio rpath", the kernel stops the process
  with SIGABRT. So the helper has no pledge. It unveils "/" with no
  permissions before its loop, and so can open no file. Its only work is
  the sysctl and the write to its pipe.
- The cost is one sysctl(2) every 2 seconds, and a write to the pipe
  only when the list changes.
- A disk that attaches is in the list at once, with no DUID. The DUID
  shows when the kernel has read the disklabel. So disktool tells the same
  disk from a different one by the DUID of the label that it reads, not
  by the list.
- A vnd that detaches leaves the list only when no process holds it
  open. The flusher of Apply held each disk open, so it now opens a disk
  for its Apply only, and closes it after.
- The name of the device: disktool shows the "label:" field of the
  disklabel that the kernel gives (the pack name). On a virtio disk it is
  "Block Device". What a real USB stick shows, and a blank stick, waits
  for gate G5.

#### Order of work

1. Spike H0 (0.5 day).
2. Plugged-in disks (2.5 days).
3. `init none` (0.5 day).
4. The note, the start, `restore` and the manual (1.5 days).

#### Gate G5

The user plugs a USB stick into a machine that runs disktool: the tab
and the pop-up come. The user unplugs it with an empty queue, then with
a queue, and plugs it back. Then a different stick. Then 1.2.0.

### Phase 12: a new UUID or volume ID (1.3.0, 2 days)

ext3 and ext4 are not in this phase, nor in a later one (D35). disktool
shows them when it finds them, as now. It can delete them and move them
as blocks, as it does for NTFS. Format, check, resize, relabel and mount
refuse them already, for example "there is no check for ext4 in
OpenBSD"; uuid refuses them too.

**What you see.**

- A new UUID: the relabel form (`e`) gets a second field, "new UUID"
  (no or yes), and FILE gets the operation `uuid PART new`.
- ext2: `tune2fs -U random` of e2fsprogs. Without it: "install
  e2fsprogs".
- FAT: `mlabel -n` of mtools (D29); it gives a new volume ID. Without
  it: "install mtools".
- The info box shows the UUID of an ext2 and the volume ID of a FAT.

**What changes.** `src/ops.c` (the operation `uuid` and its rules),
`src/exec.c` (tune2fs, mlabel; backup ranges), `src/fsinfo.c` (the UUID
and the volume ID in the info box), `src/tui.c` (the field), the manual,
the README, the fish file.

**Backups.** A new UUID changes the superblock and its backups (ext2),
or the boot sector and its copy (FAT). The backup saves those ranges. A
filesystem with `metadata_csum` and no `metadata_csum_seed` has a
checksum in each group descriptor and inode that uses the UUID: tune2fs
rewrites all of them. No backup can hold that, so disktool refuses it,
and says why (D30).

**Spikes (0.5 day).**

- U0: `mlabel -n` on a partition device: which sectors change.
- U1: `tune2fs -U` on ext2, with and without `metadata_csum`: which
  sectors change.

**Results of U0 and U1, 2026-12-31 (test VM, images, mtools 4.0.50,
e2fsprogs 1.47.3).**

- The package of mtools needs the X11 libraries: `pkg_add mtools` fails
  on a system with no xbase set. The test VM got xbase80.tgz (signify
  checked). A user with no X sets cannot have a new FAT volume ID (D29).
- `mlabel -n ::` gives a new volume ID, but it takes the label away too.
  `mlabel -n ::LABEL` keeps LABEL. So disktool gives the label that the
  filesystem has now. With no label, `mlabel -n ::`.
- What `mlabel -n ::LABEL` changes: FAT16, sector 0 and the root folder
  (sector 255 of the image); FAT32, sectors 0, 2, 4 and 5 and the root
  folder. All of them are in the ranges that relabel saves now: the first
  4K of the filesystem, and its root folder.
- What `tune2fs -U random` changes on ext2 with no `metadata_csum`: one
  sector in each copy of the superblock, and nothing else. With
  `metadata_csum_seed` too: the first 1K of each copy. `e2fsck -f -n`
  passes after.
- With `metadata_csum` and no seed, it changes the group descriptors, the
  bitmaps and the inode tables too (sectors 520 to 525, 1545 to 1569 in
  steps of 2, and more). That confirms D30. `uninit_bg` (a checksum of
  each group descriptor that uses the UUID) is refused for the same
  reason.
- tune2fs does not refuse an ext2 that is not clean.
- The copies of the superblock: `mke2fs` makes `sparse_super` (copies in
  groups 0, 1 and the powers of 3, 5 and 7: about 25 on 16T).
  `newfs_ext2fs` of the base system makes none of the features: a copy
  in each group, which is thousands on a large disk.

**The backup of the copies.** A backup has at most 32 ranges, one for
each piece of the disk. The copies of `sparse_super` each get a range,
and the limit becomes 64. The copies of an ext2 with no `sparse_super`
are at the same distance from each other: they get one range that
repeats, with a step and a number of times, in one file. The list of the
backup says `range FILE FIRST COUNT STEP TIMES` for it; a list with the
three numbers of before is read as before.

**Tests.** Unit (the rules); FILE tests (uuid, and the refusals of ext3
and ext4); a new root test, test_uuid.sh: uuid of ext2 and FAT with
files, the checks after, restore.

No gate: the root tests are the proof, as in Phase 5.

**Phase 12 as built, 2026-12-31.**

- `e` has the field "new UUID" (ext2) or "new volume ID" (FAT), no or
  yes. With the label as it is and yes, only `uuid PART new` goes in the
  queue. With a new label too, relabel goes first and uuid after it.
- uuid takes ext2 and FAT12, FAT16 and FAT32. It refuses ext3 and ext4
  (D35), an ext2 with `metadata_csum` and no `metadata_csum_seed`, an
  ext2 with `uninit_bg` (D30), and the other kinds. With no tune2fs or
  mlabel, it says which package to install.
- After the change, disktool reads the filesystem again: the same kind,
  the same label, a UUID that is not the old one. It says "read back:
  the UUID is X, and the label is as it was", and runs the check.
- The info box shows "UUID:" for ext2 and "volume ID:" for FAT, and "a
  new one (queued)" while uuid is in the queue.
- The backup: FAT saves the ranges of relabel. ext2 saves the first 4K
  and each copy of the superblock: with `sparse_super2`, the two groups
  that it names; with `sparse_super`, groups 1 and the powers of 3, 5
  and 7; with neither, one range that repeats. restore writes each piece
  of a repeating range and reads it back.
- The test images got a fixed FAT volume ID (makefs `volume_id`): with
  none, makefs makes one from the time, and the info box screens changed
  at each run.
- Tests: unit test_uuid (the rules); FILE uuid-ext2, uuid-fat,
  refuse-uuid-ffs; test_tui section 17; root test_uuid.sh (ext2 of
  newfs_ext2fs and of mke2fs, FAT16, FAT32, with files: apply, restore,
  restore.sh, refusals). make test, test_uuid, test_relabel, test_fat
  and test_apply pass on the test VM.

### Phase 13: find lost partitions (1.4.0, 8 days)

**What you see.** Key `L` (D31) on a disk, or `disktool find DISK`,
searches the free space of the disk for filesystems and tables that no
entry holds: an entry deleted by mistake, a disk whose table was
overwritten.

A pop-up shows the progress ("40%, 95G of 238G, 2 found", esc stops),
then a list:

```
┌ found on sd2 ─────────────────────────────────────────┐
│ > ffs2      sectors 2048 to 4196351       2.0G  /home  │
│   fat32     sectors 4196352 to 4720639  256.0M  "DATA" │
│   disklabel sector 4720705: 4 letters, duid 1a2b...   │
└──────────────────────────── enter: recover   esc: close ┘
```

Enter on a line queues `recover`: a new entry or letter at exactly that
place and size, of the right type, with no format. The data stays. The
preview shows it, and Apply writes only the table.

**What it looks for.** At each 1M boundary, and at sectors 63 and 64 (the
starts of old disks), it reads the few sectors that tell a filesystem:

- FAT: the boot sector, sector 0;
- ext2, ext3, ext4: the superblock, sector 2 (`recover` writes the
  table entry only, so a lost ext3 or ext4 comes back too, D35);
- FFS1 and FFS2: the superblock at 8K and at 64K;
- a disklabel: its magic number in sector 1 of an old OpenBSD
  partition, with its letters;
- a GPT whose primary header is damaged: the backup header at the end
  of the disk;
- NTFS and Linux swap: shown, with "not supported".

For each find, the size comes from the superblock, and disktool checks
that the other fields agree. Only what passes is in the list.

**Rules (D31).**

- The search only reads. It looks in the free space by default; the
  whole disk on request.
- `recover` writes the table only. It refuses a place that overlaps an
  entry or a letter.
- Apply reads the superblock again before it writes, and stops when it
  is gone.
- A quick search only, in this phase: the boundaries above. A search of
  every sector takes hours on a large disk; it is later, if at all.

**What changes.** A new source file, find.c (the search, with the probes of
`fsinfo.c`); the operation `recover` in `src/ops.c`; the command `find`
in `src/main.c`; the key, the progress and the list in `src/tui.c`.

**Tests.** Disk images with lost partitions (`tests/images`: a deleted
FFS2, a FAT32, an ext2, a lost disklabel, a GPT with no primary header);
unit; FILE tests of `recover`; golden screens; a root test that deletes
an entry with data, finds it, recovers it, and compares the sums of the
files.

**Spike F0 (0.5 day).** The time of a quick search on the 8G test disk,
and how many false finds it gives on a disk full of old data.

**Spike F0 results, 2026-12-31** (the disks of the test VM, read only):

| Disk | Search | Places read | Time |
|------|--------|-------------|------|
| 8G | the free space, 1.4G | 1483 | 0.79 s |
| 8G | the whole disk | 8192 | 6.6 s |
| 4G | the whole disk | 4096 | 2.0 s |

No false finds. Each find was a real old structure: an old disklabel on
each disk, and an old ext2 inside a partition of today, which the list
gives with "it overlaps d". A step of 1M alone misses the letters of
OpenBSD: the installer starts them at 64 + N, or at a 16K boundary. So
the search reads more places in the same window (below).

**Phase 13 as built, 2026-12-31.**

- The places: each 1M of the free space (or of the disk with `-a`), and
  63 and 64 sectors after it; the start of each free space, and the start
  rounded up to 8K, 16K, 32K and 64K. Each place reads 72K at most: the
  FFS superblocks at 8K and 64K are in it.
- The checks: FAT needs 55AA, a media byte, and the first FAT entry
  that agrees with it. ext2 needs group 0 and fields that agree. FFS needs
  the superblock and the header of cylinder group 0. A disklabel needs its
  checksum, and partitions inside the disk. NTFS and Linux swap show with
  why recover does not take them.
- A disklabel of a disk with no MBR or GPT is in sector 1 only: a find
  somewhere else says so, and has no recover. A disklabel in free space
  gives `recover mbrN` or `recover gptN` with `found=disklabel`: an
  OpenBSD entry at its place. Its letters show after Apply, when disktool
  reads the disk again; operations on letters wait until then.
- A GPT with a damaged primary header, or with no protective MBR, gives
  `init gpt` and a `recover` line for each entry that holds a find (a
  `create` line for the others). Enter asks before it queues them all.
- `disktool find` prints for each find the lines that bring it back, on a
  running model: the second find gets the next free letter. A find that
  an earlier line brings back says so.
- An FFS goes in a letter inside the OpenBSD area; ext2 and FAT go in a
  letter or an entry. A place outside the area, or a disklabel sector
  inside a FAT or ext2, is refused with why.
- Apply reads each found sector again before the first write, and stops
  when the find is not there ("nothing is written"). After the write, it
  reads the filesystem back through the new letter or entry.
- The list stays open after Enter, so you can queue more than one find;
  a queued find shows "in the queue now". Escape or q closes it.
- Tests: unit test_find and test_recover; images lost-letter, lost-entry,
  lost-openbsd and lost-gpt (show, find, find -a); 8 FILE tests; real
  applies on the images in test_ops.sh (one where the superblock goes
  first); test_tui section 18; root test_find.sh (an FFS2, an ext2 and a
  FAT16 with files, deleted and recovered: the same sums, and the checks
  pass; a find that is gone stops Apply).

### Phase 14: move the OpenBSD partition (1.5.0, 8 days)

D6 put it after 1.0.0. `move gpt1 at=SECTOR` (or `mbr3`), and `v` on the
OpenBSD partition, move the entry, the disklabel and all its letters
with their data. c stays the whole disk. Letters that the kernel makes
from other entries (such as i, from the EFI partition) do not move. It
makes room at the start of a disk, such as for an EFI partition on an
old MBR disk, or for a FAT partition before it to grow.

**How.**

- One range: from the disklabel to the end of the last letter. The move
  engine copies it in pieces, with the journal, so `resume finish` and
  `resume back` work as for one partition.
- Then the new tables: the start of the entry, the bounds of the
  disklabel, and the offset of each letter move by the same number of
  sectors. The disklabel is written at its new place and read back.
- The DUID and the letters stay, so the fstab lines stay.

**Rules (D32).**

- Nothing on the disk in use: no letter mounted, no swap, no chunk. So
  not the disk of the running system; a second disk, or a disk from
  another machine.
- A disk that boots by MBR: the boot code in the OpenBSD partition
  holds the place of `/boot`, so the queue runs `installboot` again
  after the move. A disk that boots by EFI on a GPT needs nothing more.
  disktool finds out from the disk, and says it.

**What changes.** `src/ops.c` (the rule of D6 goes, the operation shifts
every letter), `src/exec.c` (the range, the tables), `src/move.c` (only
if M0 finds that it must), the manual.

**Tests.** Unit (the shift of the label); FILE tests; the crash test of
Phase 6 on the whole area (stops at random pieces, then finish or back,
and the sums of the files); a root test; the boot test of Phase 7 (a VM
starts from the disk after the move), by MBR and by EFI.

**Spike M0 (0.5 day).** The engine with a range that holds a disklabel
and several filesystems; how to find out that a disk boots by MBR.

**Spike M0 results, 2026-12-31** (a vnd disk of 800M in the test VM: an
MBR, the OpenBSD partition at sector 2048 with an FFS2 on a, an ext2 on
d, a FAT16 on e, files on each, and installboot):

- A move by hand works: dd of sectors 2048 to the end of e, 200M up; the
  MBR entry to the new start (fdisk); the disklabel with each offset and
  both bounds 409600 higher. The sums of the files are the same, and
  fsck_ffs and fsck_msdos pass.
- `disklabel -R` of that text gave the disk a new DUID, though the text
  kept the old one. disktool writes the disklabel itself (as for area and
  resize), and the read back compares the DUID.
- A raw write over the sector of the disklabel works, through c and
  through a; the kernel keeps its own copy of the label until it reads
  the disk again. So the rule "the move never writes the label sector" is
  disktool's, for safety, not the kernel's.
- installboot puts biosboot in sector 0 of the OpenBSD partition: "eb 3c
  90", then "OpenBSD" in bytes 3 to 9, and 55AA. biosboot holds the place
  of /boot as a sector of the disk ("part offset 411648" in the output of
  installboot), so it is wrong after a move. The boot code of the MBR
  reads the start from the table, so it stays right. disktool's
  installboot on a GPT writes no biosboot: sector 0 of the OpenBSD
  partition is zeros there.
- `installboot -r FOLDER DISK /usr/mdec/biosboot FOLDER/boot` keeps the
  /boot of the disk (the same file after it), and changes 2 bytes of
  biosboot.

So the design:

- What moves is one range: from the start of the entry (with sector 0,
  biosboot) to the end of the last letter of the disklabel.
- The copy does not blank the label sector: the new place gets a copy of
  the old disklabel, with the same DUID. The old label sector is never
  written while the tables show the old place. On a move to lower
  sectors, the data that goes there is kept in the journal, and written
  after the tables. So after a stop at any point, the disk has a
  disklabel with its DUID: the old one, or its copy at the new place.
- The tables: the MBR or GPT entry, then the disklabel (the bounds and
  each own letter shifted). Letters from other entries, and c, stay.
- A stop between the two writes leaves the entry at the new place with
  the old letters. resume finish sees it (the journal has the old start
  of the area), and writes the disklabel.
- A disk boots by MBR when sector 0 of the OpenBSD partition holds
  biosboot. Then the move runs installboot again, with the disk's own
  /boot. With no /boot on a, it says that the disk does not boot.

**Phase 14 as built, 2027-01-01.**

- `move mbrN at=` or `move gptN at=` on the OpenBSD entry, and `v` on its
  row (the form says that the disklabel and letters move with it). The
  rule of D6 is gone.
- The checks (D32): a disklabel in sector 1 of the entry, not new in the
  queue; nothing of the disk in use (each letter, c, and the letters of
  other entries); no letter that is stale, outside the area, or overlaps;
  no filesystem with a problem; c with no filesystem (its data would not
  move). The entry must fit at the new place, as any entry.
- What moves: from the start of the entry to the end of the last own
  letter. The tables: the entry, the bounds of the area, the label sector
  and each own letter by the same number of sectors; c and the letters of
  other entries stay.
- The journal head has `area` (the old start of the area) and `boot`. The
  data for the old label sector waits in the journal (bytes 5120 to 5631
  hold its head) and goes there after the tables (dt_move_saved). A
  put-back reads it from there, as the old label sector was never
  written.
- Resume knows a third place: the entry shows the new place and the
  disklabel the old one (a stop between the two writes). Then finish
  writes the disklabel; back refuses ("can only be finished"). The test
  build stops there at `o`.
- After the tables: `installboot -v -r FOLDER DISK /usr/mdec/biosboot
  FOLDER/boot` when the entry held biosboot, before the journal goes, so
  that resume finish runs it again after a stop; then a check of each
  letter. With no /boot on a, it says so and writes nothing. With no
  biosboot, the steps say that a boot by UEFI needs nothing more.
- On an image, write_label took a default label when the label sector
  changed; it now takes the label that is there, as for a disk.
- Tests: unit test_move_openbsd (the shift, the steps, the refusals) and
  test_crash with a third kind (the label copied, the data for its old
  sector through the journal: 2604 stopped moves); FILE move-openbsd
  (biosboot: installboot), move-openbsd-down (the data waits),
  move-openbsd-up, move-openbsd-gpt, refuse-move-openbsd; images
  obsd-boot and obsd-raw; real moves up and down on copies of obsd-raw in
  test_ops; test_tui section 19; root test test_area.sh (16 fixed tests
  and RUNS random stopped moves).
- Left for gate G6: the boot test of Phase 7 (a VM starts from the disk
  after the move), by MBR and by UEFI, and the power cut that the user
  watches.

#### Gate G6

As G2: the user watches a power cut in the middle of a move of the
OpenBSD partition, then `resume finish` and the sums; and a VM that
boots from a disk after its OpenBSD partition moved. Then 1.5.0.

### Phase 15: extended and logical MBR entries (1.6.0, optional, 6 days)

**What you see.** `create mbrN type=extended` makes an extended entry
(type 0F) in a free slot of the MBR. Logical entries go in it:
`create mbr4`, `mbr5` and so on. Delete, type, format, check, resize
and move work on logical entries. The extended entry itself can be
deleted when it is empty, but not resized or moved in this phase.

**How.** disktool reads the chain of EBRs already (the image
`mbr-logical`); it now writes it too. `fdisk(8)` reads the chain, and the
tests compare with it (rule 7). The OpenBSD partition cannot be logical:
OpenBSD does not boot from one, and disktool refuses it.

**Why optional (D33).** Only disks shared with old Windows or Linux
systems use logical entries. OpenBSD does not need them, and GPT has
no limit of four entries.

**Tests.** Unit (the chain); FILE tests; golden screens; a root test
where fdisk and disktool show the same chain, and Linux-type and FAT
filesystems in logical entries pass their checks.

**Spike E0 results, 2027-01-01** (vnd disks in the test VM, OpenBSD 8.0):

- `fdisk(8)` and the reader of disktool show the same entries for each
  chain that mkimg makes, also Linux-type chains with the EBR 2048
  sectors before each logical entry.
- A fault of the kernel: `spoofmbr()` in `sys/kern/subr_disk.c` (8.0, and
  1.296 in the current sources) adds the start of the extended entry twice
  when it follows a link: `sector = start + extoff`, where `start` holds
  sector + dp_start already. On a disk with no disklabel, the kernel shows
  the first logical entry as a letter, and the next ones only by chance
  (seen with logical entries at uneven places: only i and j). With a
  disklabel, the letters come from the label, and all is well.
- Consequence: on a disk with no disklabel, disktool refuses format,
  check, relabel, uuid, resize and move of a logical entry after the
  first ("the kernel shows no letter for MBR entry N"). On a disk with a
  disklabel, it adds a letter for the entry, as for a primary entry
  (spike W0). A report to OpenBSD is the user's choice.

**Phase 15 as built, 2027-01-01.**

- Numbers: the logical entries are `mbr4` and up in the order of the
  disk, as fdisk shows them. A create or delete renumbers the entries
  after it (dt_logical_fix), and the steps say so.
- Places of the EBRs: the first is at the start of the extended entry.
  Each other one stays in its sector while that sector is after the entry
  before and before its own entry; else it goes to the sector before its
  entry. An extended entry with no logical entries gets an empty EBR (the
  signature only). Entry 0 of an EBR counts from the EBR; the link (type
  05) counts from the start of the extended entry, with the size from the
  next EBR to the end of the next entry, as Linux and fdisk write it.
- Free space in the extended entry leaves out its first sector and each
  EBR, and has the note `logical` in `show` and on the screen (one step
  in, as a logical entry). `find` does not search it: recover writes
  entries 0 to 3 only.
- Create: `create mbrN type=extended` (type 0F) in a free slot of the MBR,
  one only, never active, with no filesystem. `create mbrN` for N of 4 and
  up: with no `at=`, in the free space after the entry that is now
  `mbrN-1`; with `at=`, the place must give the number N, else a refusal
  that gives the number. After a logical entry, the first sector of the
  free space is for the EBR. Refused: the OpenBSD type, extended, active,
  and a number after the next one.
- Delete, type, flags (not `active=yes`), format, check, relabel, uuid,
  resize and move work on logical entries. Resize and move keep a logical
  entry between the entries next to it (dt_logical_room), so its number
  stays. The extended entry: delete when it is empty, and `active=` only.
- Writes: first the EBRs that are not in the old chain, then the old ones
  from the last back to the first, then sector 0, only when it changes. An
  EBR that did not change is not written, and the old CHS bytes stay when
  type, start and size are the same. The read-back compares the place of
  each EBR too.
- A chain that disktool cannot rebuild as it is (two extended entries, a
  logical entry outside the extended entry, a chain not in the order of
  the disk, an EBR that is not between its entry and the entry before)
  stays as it is: delete, type, resize and move of its entries are
  refused, and a change to a primary entry writes sector 0 only. Without
  this rule, a rewrite of such a chain lost a logical entry (test_ops).
- Backups: the EBR sectors are in the backup as `ebr-N.bin`; restore puts
  them back. A backup holds up to 192 pieces of the disk now (was 64).
- A move of a logical entry to lower sectors can go over its own old EBR.
  The kernel reads the old chain until the new one is written, so the
  data for that sector waits in the journal, as the label sector of
  Phase 14 (head line `ebr 1`), and goes there after the tables. A stop
  at each point, then finish or back, leaves the same files (unit test
  keep mode 3, root test test_logical).
- Tests: unit test_logical (create, delete, move, renumbering, refusals)
  and test_rows; FILE logical-create, logical-delete, logical-move,
  new-extended, refuse-logical, refuse-extended, refuse-badchain; image
  mbr-badchain; a real Apply on it in test_ops; test_tui section 20 (`n`
  in the free space of the extended entry); root test test_logical.sh (no
  disklabel: the refusal; a disklabel: FAT16 and ext2, delete, 18 stopped
  moves over the EBR).

**1.6.0, 2027-01-01.** The user released 1.6.0 with Phases 11 to 15 in
it. Versions 1.2.0 to 1.5.0 were not released on their own. Gates G5 and
G6 had no results at the release.

A fault found by the user before the release, on a USB stick: after
`init none`, an old disklabel stayed in sector 2049. A queue of `init
mbr`, `create mbr3 size=rest type=openbsd` and a letter with FFS2 wrote
the entry, the kernel showed the old disklabel through it, and the read
back stopped the queue before newfs. Now `create` of an OpenBSD entry
writes zeros over an old disklabel in the label sector before it writes
the entry (the steps say so), and the backup holds that sector. `recover`
is as before: it brings the disklabel back. Tests: image old-label, FILE
old-label, a real Apply on it in test_ops, and test_apply test 14 on a
vnd disk, which fails without the change with the user's message.

### Gate G5 results, 2027-01-02

The user passed gate G5 with an 8 GB USB stick on a real OpenBSD machine.

- With a build from before 1.6.0, the user deleted the MBR of the stick.
- A queue of `init mbr`, `create mbr3 size=rest type=openbsd` and a
  letter with FFS2 stopped at the read back, before newfs. This is the
  fault above: an old disklabel from earlier use of the stick.
- With 1.6.0 the queue ran to its end, and the stick has FFS2.

### Not phases of disktool

- **arm64 on a real board.** It needs a board, such as a Raspberry Pi 4.
  When the board is there: a build, `make test`, and the root tests on a
  USB disk of the board (1 day). The board is the user's.
- **A `disktool apply` step in vmtool and netboot.** A FILE could give
  the disk layout of a new VM or of an install. That work is in those
  repositories, with their own plans. It is best after 1.2.0, when the
  operations and their FILE lines are steady.

#### Decisions

D21 and D22 are taken (above). The user took D23 to D34 on 2026-12-29,
every proposal. They are in section 12 too.

| # | Decision | Taken | Other choices |
|---|---|---|---|
| D23 | How the screen sees a plug | a helper reads `hw.disknames` every 2 seconds | `/dev/hotplug` (only one reader, and `hotplugd` takes it); only `ctrl-r` |
| D24 | The tab of a new disk | it becomes the selected tab, under the pop-up | it opens behind the selected tab |
| D25 | Disks named on the command line, and `-f` | a plug opens no tab | a tab in every case |
| D26 | A different disk under the name of an unplugged disk with a queue | ask before the old queue goes; no keeps it, and the new disk waits | drop the queue with a notice; keep both tabs |
| D27 | `init none` | only a table with no entries and no disklabel | also a table with entries (which then go) |
| D28 | ext4 | replaced by D35 on 2026-12-29: no ext3 or ext4 | format, check, resize, relabel and uuid with e2fsprogs; mount refused |
| D29 | A new FAT volume ID | `mlabel -n` from the port mtools, when installed | own code that writes the 4 bytes (against rule 6, as in D17); ext only |
| D30 | A new UUID with `metadata_csum` | refused, unless the filesystem has `metadata_csum_seed` | allowed with no backup of the checksums |
| D31 | Find lost partitions | key `L`; the free space; the quick search; `recover` writes the table only | key `x`; the whole disk always; also a search of every sector |
| D32 | Move of the OpenBSD partition | only with nothing on the disk in use; `installboot` again on a disk that boots by MBR | also with letters mounted (not safe) |
| D33 | Logical MBR entries | Phase 15, optional, last | drop them from the plan |
| D34 | The order of the phases | 11, 12, 13, 14, 15 | 14 before 13; 11 only, then stop |
| D35 | ext3 and ext4 | none, as OpenBSD does not support them (the user's choice, 2026-12-29): shown, deleted and moved as blocks; found by Phase 13; every other operation refused | ext3 as an ext2 with no journal, and ext4 with e2fsprogs (D28) |

#### Risks

| Risk | What we do |
|---|---|
| The helper costs CPU or misses a quick unplug and plug | one sysctl every 2 seconds is small; the DUID tells the same disk from a different one |
| A disk is read while it attaches, and the read fails | the tab shows "cannot be read (why)", as a refresh does, and the next change reads it again |
| A quick search finds false filesystems in old data | each find must pass the checks of its superblock; the list says what it found; `recover` writes no data, and `restore` puts the table back |
| A power cut in the middle of a move of the whole OpenBSD partition | the journal of Phase 6; the crash test; gate G6 |
| A logical chain that other systems read in another way | fdisk as the reference; Phase 15 is optional |

Phases 11 to 14 are about 23 working days; Phase 15 adds about 6.

Phases 0 to 6 are the core: about 57 working days. With Phases 7 and 9 it is
about 68 days; Phase 8 adds about 8 more.

## 10. Risks

| Risk | What we do |
|---|---|
| A bug writes to the wrong disk | Rule 8: the test build refuses disks not on its list; Apply asks for the disk name; the queue checks the DUID before each step. |
| A bug corrupts a table | Backups and `restore` (Phase 4); every write is read back; base tools are the test reference. |
| A move is stopped halfway | Journal, resume and put-back; gate G2. |
| Spoofed letters are taken for OpenBSD's own | S0 found how (section 2); the model compares the label with `DIOCGPDINFO` and the MBR or GPT; image tests cover spoofed and stale letters. |
| Write caching on USB disks loses the last chunks | `DIOCCACHESYNC` before each journal write; the power-cut test uses a VM, and gate G3 uses a USB stick. |
| `growfs` or `resize2fs` fails halfway | `fsck -n` before; the label change waits until the tool succeeds where it can; for a grow, the old label is in the backup. |
| The automatic layout copied from `editor.c` goes out of date | Copied in Phase 7 (S3 changed); `test_auto.sh` compares it with `disklabel -A` at 24 disk sizes and 4 kinds of table, on each new release of OpenBSD. |
| The serial console shows lines as rubbish | ASCII mode (D13), tested in S2. |
| A base tool makes a broken filesystem with exit 0 (S1: `newfs_msdos` at 3072 MB) | A check after each format; tests at many sizes. |
| A port damages a filesystem on the raw device (S1: `e2label`) | The ports get the block device only; a test checks the device name. |
| More work than planned | The phases release on their own: 0.2.0 is already a useful viewer, 0.4.0 a useful editor. |

## 11. After 1.0.0

Phases 11 to 15 (section 9) plan most of the items below.

- Moving the OpenBSD partition with all its letters (D6).
- arm64 tested on a real board, such as a Raspberry Pi 4.
- A step in vmtool and netboot that uses `disktool apply` for disk layouts.
- From gate G3: a default start after the disklabel for ext2 and FAT (at
  sector 2048 they are refused, rightly, because the disklabel is in
  sector 2049).
- From gate G3: a progress line and a key that reads the disks again are
  in Phase 10.
- From gate G3: a "read back" line from `restore`, as Apply prints. It
  reads each range back already.
- From the comparison with GParted (2026-12-28), not in Phase 10:
  extended and logical MBR entries; a search for lost partitions (data
  rescue); a new UUID for FAT and ext2; FFS shrink stays out of scope
  (D3). ext3 and ext4 stay out too (D35).

## 12. Decisions

Taken by the user on 2026-12-25: every recommendation (D1 to D15), and on
2026-12-29: every proposal of Phase 10 (D16 to D20), D21 and D22, and
every proposal of Phases 11 to 15 (D23 to D34).
The column "Other
choices" keeps what was not chosen.

| # | Decision | Taken | Other choices |
|---|---|---|---|
| D1 | Name | `disktool`, after dhcptool, unboundtool and vmtool | `labeltool`, `partedit` |
| D2 | Language | C99 with base curses, pledge and unveil, like ntpgeo and iflist | ksh with a curses helper: no ioctls, poor TUI |
| D3 | FFS shrink | out of scope | a later research phase |
| D4 | Optional ports | use `resize2fs`, `e2label` and `fatlabel` when installed, never require them | base only |
| D5 | Table writes | own code, with `fdisk` and `disklabel` as the test reference | run `disklabel -R` and a scripted `fdisk -e`: less code, less control, and GPT names and attributes are hard to set |
| D6 | Moving the OpenBSD partition | after 1.0.0 | in Phase 6 |
| D7 | Where root tests run | a test VM on a separate hypervisor host, on its own disks only (the user's change, 2026-12-25; first proposed: a VM on the build host) | vnd on the build host itself: a bug could reach the disks of a live server |
| D8 | softraid | Phase 8, optional, after the core | in the core; or never |
| D9 | Interfaces | TUI plus `show`, `apply` and `-n` | TUI only |
| D10 | Repository | private `p4rol/disktool`, clean history, ISC, p4rol identity, `TZ=UTC` | one of the existing repositories |
| D11 | Platforms | amd64; arm64 builds and passes image tests | amd64 only |
| D12 | Mouse | no | curses mouse support for xterm |
| D13 | Line drawing | UTF-8 when the locale says so, ASCII if not | ASCII always |
| D14 | Keys | own keys (section 4.3), with `disklabel -E` keys where the meaning is the same | exactly `disklabel -E`'s keys |
| D15 | Journal and backups | `/var/db/disktool/` and `/var/backups/disktool/`; backups never deleted by disktool | a `-b DIR` option |
| D16 | Mount and unmount | an action of the screen, at once, only with an empty queue | operations in the queue (`mount-now`, `unmount`), with a FILE form |
| D17 | Relabel tools | `fatlabel` and `e2label` from the ports when installed (as D4 says); refused with "install dosfstools" or "install e2fsprogs" when not | own code that writes the label (FAT boot sector and root folder; ext2 superblock): works on a bare install, but goes against rule 6 |
| D18 | Refresh with a queue | the queue stays, checked again; ask before an operation goes | refuse a refresh while a queue is not empty |
| D19 | New DUID on a disk in use | refused | allowed, with the fstab lines changed |
| D20 | Keys | refresh `ctrl-r`; relabel `e`; mount and unmount `o`; new DUID `t` on the disk row | `R`, `L` and `M` (capitals, which disktool does not use yet); `i` for the DUID, as `disklabel -E` (but `i` is the info box) |
| D21 | A disk that is plugged in | opens its own tab at once, with a pop-up notice that says what happened (the user's words) | a notice only, and the tab with `ctrl-r` |
| D22 | The length of the manual | no word limit; 25 words a sentence stays (the user's words) | at most 2000 words |
| D23 | How the screen sees a plug | a helper reads `hw.disknames` every 2 seconds | `/dev/hotplug` (only one reader, and `hotplugd` takes it); only `ctrl-r` |
| D24 | The tab of a new disk | it becomes the selected tab, under the pop-up | it opens behind the selected tab |
| D25 | Disks named on the command line, and `-f` | a plug opens no tab | a tab in every case |
| D26 | A different disk under the name of an unplugged disk with a queue | ask before the old queue goes; no keeps it, and the new disk waits | drop the queue with a notice; keep both tabs |
| D27 | `init none` | only a table with no entries and no disklabel | also a table with entries (which then go) |
| D28 | ext4 | replaced by D35 on 2026-12-29: no ext3 or ext4 | format, check, resize, relabel and uuid with e2fsprogs; mount refused |
| D29 | A new FAT volume ID | `mlabel -n` from the port mtools, when installed | own code that writes the 4 bytes (against rule 6, as in D17); ext only |
| D30 | A new UUID with `metadata_csum` | refused, unless the filesystem has `metadata_csum_seed` | allowed with no backup of the checksums |
| D31 | Find lost partitions | key `L`; the free space; the quick search; `recover` writes the table only | key `x`; the whole disk always; also a search of every sector |
| D32 | Move of the OpenBSD partition | only with nothing on the disk in use; `installboot` again on a disk that boots by MBR | also with letters mounted (not safe) |
| D33 | Logical MBR entries | Phase 15, optional, last | drop them from the plan |
| D34 | The order of the phases | 11, 12, 13, 14, 15 | 14 before 13; 11 only, then stop |
| D35 | ext3 and ext4 | none, as OpenBSD does not support them (the user's choice, 2026-12-29): shown, deleted and moved as blocks; found by Phase 13; every other operation refused | ext3 as an ext2 with no journal, and ext4 with e2fsprogs (D28) |
