# Phase 13: a GPT disk that lost two entries: the EFI system partition
# (FAT32) at sector 64, and a Linux partition (ext2) right after the
# OpenBSD partition.
size 1048576
gpt
put 64 fat32.img
gptpart 1 openbsd 81984 491520 OpenBSD
label 3333333333333333 81984 573504
part a 81984 65536 4.2BSD
put 81984 ffs2.img
put 573504 ext2.img
