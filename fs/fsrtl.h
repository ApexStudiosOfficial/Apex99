/*
 * fsrtl.h - file system run-time helpers shared by CDFS and FAT
 */
#ifndef _FSRTL_H_
#define _FSRTL_H_
#include "../kernel/inc/apex.h"

static inline NTSTATUS FsRtlComplete(PIRP Irp, NTSTATUS Status, ULONG_PTR Information)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

/* Directory-query output builder for FILE_DIRECTORY_INFORMATION lists. */
typedef struct _FSRTL_DIR_BUILDER {
    PUCHAR Buffer;
    ULONG Length;
    ULONG Used;
    PFILE_DIRECTORY_INFORMATION Last;
    ULONG Count;
} FSRTL_DIR_BUILDER;

static inline BOOLEAN FsRtlAddDirEntry(FSRTL_DIR_BUILDER *B, PCWSTR Name, ULONG NameChars, ULONG Attributes,
                                       ULONGLONG Size, ULONGLONG AllocSize, LARGE_INTEGER Created,
                                       LARGE_INTEGER Written, LARGE_INTEGER Accessed, ULONG Index)
{
    ULONG need = FIELD_OFFSET(FILE_DIRECTORY_INFORMATION, FileName) + NameChars * 2;
    ULONG start = ALIGN_UP(B->Used, 8);
    if (start + need > B->Length) return FALSE;
    PFILE_DIRECTORY_INFORMATION e = (PFILE_DIRECTORY_INFORMATION)(B->Buffer + start);
    memset(e, 0, FIELD_OFFSET(FILE_DIRECTORY_INFORMATION, FileName));
    e->FileIndex = Index;
    e->CreationTime = Created;
    e->LastWriteTime = Written;
    e->ChangeTime = Written;
    e->LastAccessTime = Accessed;
    e->EndOfFile.QuadPart = (LONGLONG)Size;
    e->AllocationSize.QuadPart = (LONGLONG)AllocSize;
    e->FileAttributes = Attributes ? Attributes : FILE_ATTRIBUTE_NORMAL;
    e->FileNameLength = NameChars * 2;
    memcpy(e->FileName, Name, NameChars * 2);
    if (B->Last) B->Last->NextEntryOffset = (ULONG)((PUCHAR)e - (PUCHAR)B->Last);
    B->Last = e;
    B->Used = start + need;
    B->Count++;
    return TRUE;
}

/* split "\a\b\c" into components; returns length of the next component and advances *Path */
static inline ULONG FsRtlNextComponent(PCWSTR *Path, PCWSTR *Start)
{
    PCWSTR p = *Path;
    while (*p == '\\') p++;
    *Start = p;
    while (*p && *p != '\\') p++;
    ULONG n = (ULONG)(p - *Start);
    *Path = p;
    return n;
}

static inline BOOLEAN FsRtlNamesEqual(PCWSTR A, ULONG LenA, PCWSTR B, ULONG LenB)
{
    if (LenA != LenB) return FALSE;
    for (ULONG i = 0; i < LenA; i++)
        if (RtlUpcaseUnicodeChar(A[i]) != RtlUpcaseUnicodeChar(B[i])) return FALSE;
    return TRUE;
}

#endif
