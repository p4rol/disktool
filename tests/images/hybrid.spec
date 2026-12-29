# GPT with a hybrid MBR: an MBR entry beside the protective one.  OpenBSD
# reads the MBR and ignores the GPT, so the disk has no OpenBSD partition
# and the label is looked for in sector 1.
size 1048576
gpt
mbr 1 0c 64 81920
gptpart 0 msdata 64 81920 data
gptpart 1 openbsd 81984 966559
label 1616161616161616 81984 1048543
part a 81984 65536 4.2BSD
