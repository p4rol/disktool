# An EFI system partition (FAT16) in the MBR, and its spoofed letter i
# saved in the label, as disklabel(8) saves it (spike S0).
size 1048576
mbr 0 ef 64 65536
put 64 fat16.img
mbr 3 a6 65600 982976 active
label 2222222222222222 65600 end
part a 65600 65536 4.2BSD
put 65600 ffs2.img
part i 64 65536 MSDOS
