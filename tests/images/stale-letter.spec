# As mbr-efi, but the MBR entry is gone: letter i is stale (spike S0).
size 1048576
put 64 fat16.img
mbr 3 a6 65600 982976 active
label 2323232323232323 65600 end
part a 65600 65536 4.2BSD
part i 64 65536 MSDOS
