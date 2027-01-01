# No table, and an old disklabel in sector 2049: the disklabel of an
# OpenBSD entry at sector 2048, whose MBR was wiped.
size 262144
mbr 3 a6 2048 260096
label 7777777777777777 2048 end
part a 2048 65536 4.2BSD
poke 510 00 00
