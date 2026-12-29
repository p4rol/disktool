# GPT: an EFI system partition (FAT32) and the OpenBSD partition, with
# the spoofed letter i saved in the label.
size 1048576
gpt
gptpart 0 efi 64 81920 EFI
put 64 fat32.img
gptpart 1 openbsd 81984 966559 OpenBSD
label 5555555555555555 81984 1048543
part a 81984 65536 4.2BSD
put 81984 ffs2.img
part i 64 81920 MSDOS
