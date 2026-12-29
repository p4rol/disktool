# An MBR with no entries, and a disklabel in sector 1 of the disk: init
# none refuses it (D27).
size 65536
mbrempty
label 2424242424242424 0 end
part a 64 8192 4.2BSD
