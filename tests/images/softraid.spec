# softraid chunks (fstype RAID) in the label: chunk 2 of a RAID 1, a
# CRYPTO chunk, a RAID partition with no metadata, metadata of an older
# version, and chunk 1 of the RAID 1 of a. An image: no chunk is attached.
size 1048576
mbr 3 a6 64 1048512 active
label 2222222222222222 64 end
part a 64 131072 RAID
softraid 64 1 1 2 130544 sd4 sd1a sd2a
part d 131136 65536 RAID
softraid 131136 C 0 1 65008 sd5 sd2d
part e 196672 65536 RAID
part f 262208 65536 RAID
softraid 262208 1 0 2 65008 sd6 sd2f sd3f
poke 134258696 05
part h 327744 131072 RAID
softraid 327744 1 0 2 130544 sd4 sd1a sd2a
