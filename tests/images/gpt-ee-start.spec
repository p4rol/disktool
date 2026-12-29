# GPT whose protective MBR entry starts at sector 2, not 1.  OpenBSD reads
# the MBR and ignores the GPT.
size 1048576
gpt
gptpart 0 openbsd 64 1048479 OpenBSD
label 1717171717171717 64 1048543
part a 64 65536 4.2BSD
poke 454 02
