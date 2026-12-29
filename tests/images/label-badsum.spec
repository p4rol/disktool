# A disklabel with a wrong checksum is not used, as by the kernel.
size 1048576
mbr 3 a6 64 1048512 active
label 1212121212121212 64 end
part a 64 65536 4.2BSD
poke 33304 58
