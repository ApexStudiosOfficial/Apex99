#!/bin/sh
# build.sh exfat|ntfs
F="-m64 -std=gnu11 -ffreestanding -fno-builtin -fshort-wchar -mno-red-zone -O1 -g -w -fno-pie -fno-stack-protector -I../../build64/gen -I../../kernel/inc"
case $1 in exfat) SRC=../../fs/exfat/exfat.c; E=ExfatDriverEntry;; ntfs) SRC=../../fs/ntfs/ntfs.c; E=NtfsDriverEntry;; ext4) SRC=../../fs/ext4/ext4.c; E=Ext4DriverEntry;; esac
gcc $F -c $SRC -o $1.o && gcc $F -DDRIVER_ENTRY=$E -c harness.c -o h_$1.o && gcc -m64 -no-pie -fsanitize=address -o t_$1 h_$1.o $1.o 2>&1 | head
