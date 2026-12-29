# MBR with an OpenBSD partition; FFS2, FFS1 and ext2 in the label; free
# space at the end of the OpenBSD area.
size 2097152
mbr 3 a6 64 2097088 active
label 1111111111111111 64 end
part a 64 65536 4.2BSD
put 64 ffs2.img
part b 65600 131072 swap
part d 196672 65536 4.2BSD
put 196672 ffs1.img
part e 262208 65536 ext2fs
put 262208 ext2.img
