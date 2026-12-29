# A FAT32 whose FAT has no room for all its clusters, the fault that
# newfs_msdos made at 3072 MB (spike S1). The test sets @FATPOKE@.
size 1048576
mbr 0 0c 64 81920
put 64 fat32.img
poke @FATPOKE@
mbr 3 a6 81984 966592 active
label 1515151515151515 81984 end
part a 81984 65536 4.2BSD
