# Phase 13: an MBR disk that lost its OpenBSD entry. The disklabel is
# still in the sector after the start of the partition, with a and its
# FFS2.
size 1048576
mbr 0 0c 2048 81920
put 2048 fat32.img
labelat 83969
label 4444444444444444 83968 end
part a 83968 65536 4.2BSD
put 83968 ffs2.img
