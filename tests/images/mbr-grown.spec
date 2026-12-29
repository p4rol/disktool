# A disk that has grown, with an MBR: the OpenBSD partition, its area and
# c still end at the old end; ext2 is the last partition.
size 2097152
mbr 3 a6 64 1048512 active
label 7777777777777777 64 1048576
part a 64 65536 4.2BSD
put 64 ffs2.img
part c 0 1048576 unused
part d 65600 65536 ext2fs
put 65600 ext2.img
