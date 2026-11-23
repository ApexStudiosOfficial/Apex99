#!/bin/sh
# build.sh exfat|ntfs
F="-m64 -std=gnu11 -ffreestanding -fno-builtin -fshort-wchar -mno-red-zone -O1 -g -w -fno-pie -fno-stack-protector -I../../build64/gen -I../../kernel/inc"
# exFAT and NTFS also get their formatters (t_X IMAGE format [LABEL])
case $1 in exfat) SRC=../../fs/exfat/exfat.c; FMT=../../fs/exfat/exfatfmt.c; FN=ExFatFormatVolume; E=ExfatDriverEntry;;
           ntfs) SRC=../../fs/ntfs/ntfs.c; FMT=../../fs/ntfs/ntfsfmt.c; FN=NtfsFormatVolume; E=NtfsDriverEntry;;
           ext4) SRC=../../fs/ext4/ext4.c; E=Ext4DriverEntry;; esac
O=
if [ -n "$FMT" ]; then gcc $F -c $FMT -o fmt_$1.o && O=fmt_$1.o; D=-DFORMATTER=$FN; fi
gcc $F -c $SRC -o $1.o && gcc $F -DDRIVER_ENTRY=$E $D -c harness.c -o h_$1.o && gcc -m64 -no-pie -fsanitize=address -o t_$1 h_$1.o $1.o $O 2>&1 | head
