# Security

## Reporting a vulnerability

Please report a vulnerability privately: on GitHub, open the repository's
Security tab and choose "Report a vulnerability". Do not open a public
issue for it. Say which version you used (`disktool -V`), what you did, and
what happened.

## Supported versions

Only the latest release gets security fixes.

## What disktool can do

disktool is a C program for OpenBSD, and it is not setuid. On a real disk,
it needs root: it reads and writes the disk, and runs the base tools that
make, check and grow filesystems.

- Nothing is written before Apply. Apply shows each step, and writes only
  when you type the name of the disk.
- Before its first write, Apply saves the tables in
  `/var/backups/disktool/`. `disktool restore` puts them back.
- Before each operation, Apply reads the disk again, and stops if the disk
  is not as the queue expects.
- disktool changes nothing in use: a mounted filesystem, active swap, or a
  chunk of an attached softraid volume.
- Each mode runs under pledge(2) and unveil(2). `show` and `apply -n` keep
  only `stdio`. Apply and the screen see only what Apply needs: the disks,
  the base tools, the boot files, `/etc/fstab`, the backups, the journal
  and `/tmp`. The screen can also write a queue file in the current folder.
- The test build refuses every disk that is not on its list.

disktool opens no network connection.
