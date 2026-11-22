/*
 * ex.h - Executive support (pool, fast mutex), Object Manager, Run-time library
 */
#ifndef _EX_H_
#define _EX_H_

#include <stdarg.h>

/* ------------------------------------------------------------ pool */
typedef enum _POOL_TYPE { NonPagedPool = 0, PagedPool = 1, NonPagedPoolNx = 512 } POOL_TYPE;

VOID  ExInitializePool(VOID);
PVOID ExAllocatePoolWithTag(POOL_TYPE PoolType, SIZE_T NumberOfBytes, ULONG Tag);
PVOID ExAllocatePoolZero(POOL_TYPE PoolType, SIZE_T NumberOfBytes, ULONG Tag);
VOID  ExFreePoolWithTag(PVOID P, ULONG Tag);
#define ExAllocatePool(t, n) ExAllocatePoolWithTag((t), (n), 'enoN')
#define ExFreePool(p)        ExFreePoolWithTag((p), 0)

typedef struct _POOL_STATISTICS {
    ULONG BytesAllocated;
    ULONG BytesFree;
    ULONG Allocations;
    ULONG LargeAllocations;
} POOL_STATISTICS;
VOID ExQueryPoolStatistics(POOL_STATISTICS *Stats);

/* ------------------------------------------------------------ fast mutex */
typedef struct _FAST_MUTEX {
    LONG Count;
    KPOINTER(PKTHREAD) Owner;
    KEVENT Event;
    KIRQL OldIrql;
} FAST_MUTEX, *PFAST_MUTEX;

VOID ExInitializeFastMutex(PFAST_MUTEX Mutex);
VOID ExAcquireFastMutex(PFAST_MUTEX Mutex);
VOID ExReleaseFastMutex(PFAST_MUTEX Mutex);

/* ------------------------------------------------------------ Object Manager */
typedef struct _OBJECT_TYPE *POBJECT_TYPE;
typedef VOID (*OB_DELETE_METHOD)(PVOID Object);

typedef struct _OBJECT_TYPE {
    BOOLEAN ParseStop;          /* lookups stop here and return the rest of the path (devices) */
    UNICODE_STRING Name;
    WCHAR NameBuffer[32];
    ULONG Index;
    ULONG TotalNumberOfObjects;
    OB_DELETE_METHOD DeleteProcedure;
} OBJECT_TYPE;

typedef struct _OBJECT_DIRECTORY {
    LIST_ENTRY Entries;         /* OBJECT_HEADER.DirectoryEntry */
    ULONG Count;
} OBJECT_DIRECTORY, *POBJECT_DIRECTORY;

typedef struct _OBJECT_SYMBOLIC_LINK {
    UNICODE_STRING Target;
} OBJECT_SYMBOLIC_LINK, *POBJECT_SYMBOLIC_LINK;

typedef struct _OBJECT_HEADER {
    LONG PointerCount;
    LONG HandleCount;
    POBJECT_TYPE Type;
    POBJECT_DIRECTORY Directory;
    LIST_ENTRY DirectoryEntry;
    UNICODE_STRING Name;
    ULONG Signature;
    ULONG Reserved;
    ULONGLONG Body;             /* object body starts here (8-byte aligned) */
} OBJECT_HEADER, *POBJECT_HEADER;

#define OBJECT_TO_OBJECT_HEADER(o)  CONTAINING_RECORD((o), OBJECT_HEADER, Body)
#define OBJECT_HEADER_SIGNATURE     0x4A424F41  /* 'AOBJ' */

extern POBJECT_TYPE ObDirectoryObjectType;
extern POBJECT_TYPE ObSymbolicLinkObjectType;
extern POBJECT_TYPE ObTypeObjectType;
extern POBJECT_DIRECTORY ObpRootDirectory;

VOID     ObInitSystem(VOID);
NTSTATUS ObCreateObjectType(PCWSTR Name, OB_DELETE_METHOD Delete, POBJECT_TYPE *TypeOut);
NTSTATUS ObCreateObject(POBJECT_TYPE Type, PCWSTR Name, ULONG BodySize, PVOID *ObjectOut);
NTSTATUS ObReferenceObjectByName(PCWSTR Name, POBJECT_TYPE Type, PVOID *ObjectOut);
NTSTATUS ObReferenceObjectByPath(PCWSTR Name, PVOID *ObjectOut, PWCHAR Remaining, ULONG RemainingChars);
NTSTATUS ObDeleteObjectName(PCWSTR Name);   /* remove a permanent name (symbolic links) */
LONG     ObReferenceObject(PVOID Object);
LONG     ObDereferenceObject(PVOID Object);
NTSTATUS ObCreateSymbolicLink(PCWSTR LinkName, PCWSTR Target);
NTSTATUS ObCreateDirectory(PCWSTR Name, POBJECT_DIRECTORY *DirOut);
POBJECT_TYPE ObGetObjectType(PVOID Object);
PUNICODE_STRING ObGetObjectName(PVOID Object);

typedef BOOLEAN (*POB_ENUM_CALLBACK)(PVOID Object, PUNICODE_STRING Name, POBJECT_TYPE Type, PVOID Context);
NTSTATUS ObEnumerateDirectory(PCWSTR DirectoryName, POB_ENUM_CALLBACK Callback, PVOID Context);

/* ------------------------------------------------------------ Rtl */
void   *memset(void *d, int c, SIZE_T n);
void   *memcpy(void *d, const void *s, SIZE_T n);
void   *memmove(void *d, const void *s, SIZE_T n);
int     memcmp(const void *a, const void *b, SIZE_T n);
SIZE_T  strlen(const char *s);
int     strcmp(const char *a, const char *b);
int     _stricmp(const char *a, const char *b);
int     strncmp(const char *a, const char *b, SIZE_T n);
int     _strnicmp(const char *a, const char *b, SIZE_T n);
char   *strrchr(const char *s, int c);
char   *strncat(char *d, const char *s, SIZE_T n);
char   *strcpy(char *d, const char *s);
char   *strncpy(char *d, const char *s, SIZE_T n);
char   *strcat(char *d, const char *s);
char   *strstr(const char *h, const char *n);
char   *strchr(const char *s, int c);
SIZE_T  wcslen(PCWSTR s);
PWSTR   wcscpy(PWSTR d, PCWSTR s);
PWSTR   wcsncpy(PWSTR d, PCWSTR s, SIZE_T n);
PWSTR   wcscat(PWSTR d, PCWSTR s);
PWSTR   wcschr(PCWSTR s, WCHAR c);
PWSTR   wcsrchr(PCWSTR s, WCHAR c);
int     wcscmp(PCWSTR a, PCWSTR b);
int     _wcsicmp(PCWSTR a, PCWSTR b);
int     _wcsnicmp(PCWSTR a, PCWSTR b, SIZE_T n);

#define RtlZeroMemory(d, n)        memset((d), 0, (n))
#define RtlFillMemory(d, n, c)     memset((d), (c), (n))
#define RtlCopyMemory(d, s, n)     memcpy((d), (s), (n))
#define RtlMoveMemory(d, s, n)     memmove((d), (s), (n))
#define RtlEqualMemory(a, b, n)    (memcmp((a), (b), (n)) == 0)

VOID    RtlInitUnicodeString(PUNICODE_STRING Dest, PCWSTR Source);
LONG    RtlCompareUnicodeString(PCUNICODE_STRING A, PCUNICODE_STRING B, BOOLEAN CaseInsensitive);
BOOLEAN RtlEqualUnicodeString(PCUNICODE_STRING A, PCUNICODE_STRING B, BOOLEAN CaseInsensitive);
NTSTATUS RtlDuplicateUnicodeString(PCUNICODE_STRING Source, PUNICODE_STRING Dest);
ULONG   RtlUnicodeToAnsi(PCHAR Dest, ULONG DestSize, PCWSTR Src, ULONG SrcChars);
ULONG   RtlAnsiToUnicode(PWCHAR Dest, ULONG DestChars, PCSTR Src);
WCHAR   RtlUpcaseUnicodeChar(WCHAR c);

int     _vsnprintf(char *buf, SIZE_T size, const char *fmt, va_list ap);
int     _snprintf(char *buf, SIZE_T size, const char *fmt, ...);
int     _snwprintf(PWSTR buf, SIZE_T count, PCWSTR fmt, ...);

ULONG   RtlRandom(PULONG Seed);

#endif
