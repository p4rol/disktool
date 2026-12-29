# An extended partition with two logical partitions (NTFS and swap), a
# Linux partition with ext2, and the OpenBSD partition.
size 1048576
mbr 0 83 64 65536
put 64 ext2.img
mbr 1 0f 65600 262144
logical 07 65664 65536
poke 33619971 4e 54 46 53 20 20 20 20
logical 82 131264 65536
mbr 3 a6 327744 720832 active
label 9999999999999999 327744 end
part a 327744 65536 4.2BSD
