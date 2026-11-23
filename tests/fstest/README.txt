Host-side tests for ApexOS's file system drivers (exFAT, NTFS, ext4).

harness.c compiles a driver from fs/ with stub kernel functions and runs it against an image
file on the build machine. build.sh exfat|ntfs|ext4 (needs build64/gen from an x86-64 build)
makes t_exfat, t_ntfs or t_ext4:

  t_X IMAGE ls [\FOLDER]        list a folder
  t_X IMAGE get \PATH OUT        copy a file out
  t_X IMAGE stress [N]           create, write, rename and delete N files (exFAT, NTFS)
  t_X IMAGE format [LABEL]       ApexOS's formatter on the whole image (exFAT, NTFS; Milestone 38):
                                 truncate -s 2G x.img && t_ntfs x.img format, then check it

e4test.py builds ext2/ext3/ext4 images in eight layouts with mke2fs -d (1 KB to 4 KB blocks,
64-bit, metadata_csum, no flex_bg, inline_data, bigalloc) and reads every file back.
ntfscheck.py checks an NTFS image's MFT, indexes and bitmaps; catcheck.py compares the
stress files with ntfs-3g's ntfscat. fsck.exfat checks exFAT images.
