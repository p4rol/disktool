# The primary GPT header has a wrong CRC: the backup is used.
size 1048576
gpt
gptpart 0 openbsd 64 1048479
label 7777777777777777 64 1048543
part a 64 65536 4.2BSD
poke 528 ff
