# The OpenBSD partition with biosboot in its first sector, as installboot
# writes it ("OpenBSD" after the jump, and 55AA), with free space before
# and after it: a move of it runs installboot again (Phase 14).
size 1048576
mbr 3 a6 131072 524288 active
label 3333333333333333 131072 655360
part a 131072 65536 4.2BSD
put 131072 ffs2.img
part b 196608 65536 swap
part d 262144 65536 ext2fs
put 262144 ext2.img
poke 67108864 eb 3c 90 4f 70 65 6e 42 53 44
poke 67109374 55 aa
