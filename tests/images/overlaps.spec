# Partitions that overlap, one partly outside the OpenBSD area, one that
# goes past the end of the disk, and a letter for MBR entry 0.
size 1048576
mbr 0 83 64 65536
put 64 ext2.img
mbr 3 a6 65600 917504 active
label 1414141414141414 65600 983104
part a 65600 131072 4.2BSD
part d 131072 131072 4.2BSD
part e 950000 65536 4.2BSD
part f 1040000 16384 4.2BSD
part g 64 65536 ext2fs
