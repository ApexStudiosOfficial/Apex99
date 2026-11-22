/* inflate.h - DEFLATE, gzip and zlib decompression (Milestone 31) */
#pragma once
enum { INFLATE_AUTO, INFLATE_RAW, INFLATE_ZLIB, INFLATE_GZIP };
/* a new NonPagedPool buffer (NUL-terminated) of up to Max bytes, or NULL; free with ExFreePool */
PUCHAR ApxInflate(const UCHAR *Data, ULONG Length, ULONG Kind, ULONG Max, PULONG OutLen);
