# The OpenBSD partition with free space before and after it, and two
# letters with no filesystem: test_ops puts data in them, and moves the
# partition on a copy, for real (Phase 14).
size 1048576
mbr 3 a6 131072 524288
label 6666666666666666 131072 655360
part a 131136 8192 4.2BSD
part d 147456 8192 4.2BSD
