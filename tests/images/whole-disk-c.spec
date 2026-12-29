# A filesystem on c, the whole disk, with stale partitions a to e from an
# earlier install inside it: every one of them overlaps the data on c.
size 1048576
put 0 ffs2.img
mbr 3 a6 64 1048512 active
label 3333333333333333 64 end
part c 0 1048576 4.2BSD
part a 64 65536 4.2BSD
part b 65600 65536 swap
part d 131136 262144 4.2BSD
part e 393280 655296 4.2BSD
