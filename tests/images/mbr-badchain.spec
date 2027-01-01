# An extended partition whose chain does not hold the logical partitions
# in the order of the disk: the first EBR holds the second partition.
size 524288
mbr 0 83 64 32768
mbr 1 0f 32832 131072
logical 82 98432 16384
logical 07 32896 16384
