# No MBR: a disklabel in sector 1 of the disk.
size 1048576
put 0 ffs2.img
label 1313131313131313 0 end
part a 0 65536 4.2BSD
part b 65536 65536 swap
