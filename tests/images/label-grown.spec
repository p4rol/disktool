# A disk that has grown, with no MBR: the area and c of the disklabel still
# end at the old end.
size 2097152
put 0 ffs2.img
label 8888888888888888 0 1048576
part a 0 65536 4.2BSD
part b 65536 65536 swap
part c 0 1048576 unused
