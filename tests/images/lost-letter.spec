# Phase 13: an MBR disk whose disklabel lost three letters. The FFS1 was
# d, right after a; the FAT16 starts on the first 16K boundary after the
# end of e; the ext2 is on a 1 MiB boundary. find must show the three,
# and no copy of a superblock.
size 2097152
mbr 3 a6 64 2097088 active
label 2222222222222222 64 end
part a 64 65536 4.2BSD
put 64 ffs2.img
put 65600 ffs1.img
part e 196656 65536 ext2fs
put 196656 ext2.img
put 262208 fat16.img
put 1050624 ext2.img
