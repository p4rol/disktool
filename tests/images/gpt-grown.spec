# A disk that has grown: the backup GPT is still at the old last sector.
size 2097152
gpt
gptbackup 1048575
gptpart 0 openbsd 64 1048479
label 6666666666666666 64 1048543
part a 64 65536 4.2BSD
