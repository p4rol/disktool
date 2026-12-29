# GPT with 20 small data partitions before the OpenBSD partition: more
# rows than the screen shows at 80 x 24, to test scrolling.
size 1048576
gpt
gptpart 0 msdata 2048 4096 data0
gptpart 1 msdata 6144 4096 data1
gptpart 2 msdata 10240 4096 data2
gptpart 3 msdata 14336 4096 data3
gptpart 4 msdata 18432 4096 data4
gptpart 5 msdata 22528 4096 data5
gptpart 6 msdata 26624 4096 data6
gptpart 7 msdata 30720 4096 data7
gptpart 8 msdata 34816 4096 data8
gptpart 9 msdata 38912 4096 data9
gptpart 10 msdata 43008 4096 data10
gptpart 11 msdata 47104 4096 data11
gptpart 12 msdata 51200 4096 data12
gptpart 13 msdata 55296 4096 data13
gptpart 14 msdata 59392 4096 data14
gptpart 15 msdata 63488 4096 data15
gptpart 16 msdata 67584 4096 data16
gptpart 17 msdata 71680 4096 data17
gptpart 18 msdata 75776 4096 data18
gptpart 19 msdata 79872 4096 data19
gptpart 20 openbsd 83968 964575 OpenBSD
label 1818181818181818 83968 1048543
part a 83968 65536 4.2BSD
