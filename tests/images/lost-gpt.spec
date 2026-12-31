# Phase 13: a GPT disk whose sectors 0 and 1 were written over: no MBR
# signature, no primary GPT header. The backup header at the end of the
# disk still holds the two entries.
size 1048576
gpt
gptpart 0 efi 64 81920 EFI
put 64 fat32.img
gptpart 1 openbsd 81984 966559 OpenBSD
label 5555555555555555 81984 1048543
part a 81984 65536 4.2BSD
put 81984 ffs2.img
poke 510 00 00
poke 512 00
