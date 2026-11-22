/*
 * apexdef.h - ApexOS base definitions (the equivalent of ntdef.h)
 *
 * NT-style fundamental types, status codes, lists and counted strings.
 * Kernel code is written against these names so it reads like NT code.
 */
#ifndef _APEXDEF_H_
#define _APEXDEF_H_

typedef void                VOID, *PVOID, **PPVOID;
typedef char                CHAR, *PCHAR, *PSTR, CCHAR;
typedef const char         *PCSTR;
typedef unsigned char       UCHAR, *PUCHAR, BOOLEAN, *PBOOLEAN, BYTE, *PBYTE;
typedef short               SHORT, *PSHORT, CSHORT;
typedef unsigned short      USHORT, *PUSHORT, WORD;
typedef unsigned short      WCHAR, *PWCHAR, *PWSTR;
typedef const WCHAR        *PCWSTR;
typedef int                 LONG, *PLONG, INT;
typedef unsigned int        ULONG, *PULONG, UINT, DWORD;
typedef long long           LONGLONG, *PLONGLONG;
typedef unsigned long long  ULONGLONG, *PULONGLONG;
typedef __UINTPTR_TYPE__    ULONG_PTR, *PULONG_PTR;     /* pointer-sized: 32 bits on x86, 64 on x86-64 */
typedef __SIZE_TYPE__       SIZE_T, *PSIZE_T;
typedef __INTPTR_TYPE__     LONG_PTR;
typedef LONG                NTSTATUS, *PNTSTATUS;
typedef ULONG               ACCESS_MASK;
typedef UCHAR               KIRQL, *PKIRQL;
typedef CCHAR               KPROCESSOR_MODE;
typedef LONG                KPRIORITY;
typedef ULONGLONG           PHYSICAL_ADDRESS;

typedef unsigned char       uint8_t;
typedef unsigned short      uint16_t;
typedef unsigned int        uint32_t;
typedef __UINT64_TYPE__     uint64_t;
typedef signed char         int8_t;
typedef short               int16_t;
typedef int                 int32_t;
typedef __INT64_TYPE__      int64_t;

typedef union _LARGE_INTEGER {
    struct { ULONG LowPart; LONG HighPart; };
    LONGLONG QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER;

#define TRUE    1
#define FALSE   0
#ifndef NULL
#define NULL    ((void *)0)
#endif

#define IN
#define OUT
#define OPTIONAL
#define NTAPI
#ifdef __x86_64__
#define FASTCALL
#else
#define FASTCALL        __attribute__((fastcall))
#endif
#define DECLSPEC_NORETURN __attribute__((noreturn))
#define UNREFERENCED_PARAMETER(p) ((void)(p))
#define FORCEINLINE     static inline __attribute__((always_inline))

#define FIELD_OFFSET(type, field)   ((LONG)__builtin_offsetof(type, field))
#define CONTAINING_RECORD(addr, type, field) \
    ((type *)((PCHAR)(addr) - (ULONG_PTR)__builtin_offsetof(type, field)))
#define ARRAYSIZE(a)    (sizeof(a) / sizeof((a)[0]))
#define ALIGN_UP(x, a)  (((x) + ((a) - 1)) & ~((a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((a) - 1))
#define MIN(a, b)       ((a) < (b) ? (a) : (b))
#define MAX(a, b)       ((a) > (b) ? (a) : (b))
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))

/* ------------------------------------------------------------ NTSTATUS */
#define NT_SUCCESS(s)                   (((NTSTATUS)(s)) >= 0)
#define STATUS_SUCCESS                  ((NTSTATUS)0x00000000)
#define STATUS_WAIT_0                   ((NTSTATUS)0x00000000)
#define STATUS_TIMEOUT                  ((NTSTATUS)0x00000102)
#define STATUS_PENDING                  ((NTSTATUS)0x00000103)
#define STATUS_MORE_ENTRIES             ((NTSTATUS)0x00000105)
#define STATUS_BUFFER_OVERFLOW          ((NTSTATUS)0x80000005)
#define STATUS_NO_MORE_ENTRIES          ((NTSTATUS)0x8000001A)
#define STATUS_NO_MORE_FILES            ((NTSTATUS)0x80000006)
#define STATUS_UNSUCCESSFUL             ((NTSTATUS)0xC0000001)
#define STATUS_NOT_IMPLEMENTED          ((NTSTATUS)0xC0000002)
#define STATUS_INVALID_PARAMETER        ((NTSTATUS)0xC000000D)
#define STATUS_IMAGE_ALREADY_LOADED     ((NTSTATUS)0xC000010E)
#define STATUS_NO_SUCH_DEVICE           ((NTSTATUS)0xC000000E)
#define STATUS_INVALID_DEVICE_REQUEST   ((NTSTATUS)0xC0000010)
#define STATUS_NO_MEMORY                ((NTSTATUS)0xC0000017)
#define STATUS_BUFFER_TOO_SMALL         ((NTSTATUS)0xC0000023)
#define STATUS_OBJECT_TYPE_MISMATCH     ((NTSTATUS)0xC0000024)
#define STATUS_OBJECT_NAME_INVALID      ((NTSTATUS)0xC0000033)
#define STATUS_OBJECT_NAME_NOT_FOUND    ((NTSTATUS)0xC0000034)
#define STATUS_OBJECT_NAME_COLLISION    ((NTSTATUS)0xC0000035)
#define STATUS_OBJECT_PATH_NOT_FOUND    ((NTSTATUS)0xC000003A)
#define STATUS_INSUFFICIENT_RESOURCES   ((NTSTATUS)0xC000009A)
#define STATUS_DEVICE_NOT_READY         ((NTSTATUS)0xC00000A3)
#define STATUS_DEVICE_NOT_CONNECTED     ((NTSTATUS)0xC000009D)
#define STATUS_DEVICE_BUSY              ((NTSTATUS)0x80000011)
#define STATUS_VERIFY_REQUIRED          ((NTSTATUS)0x80000016)
#define STATUS_IO_TIMEOUT               ((NTSTATUS)0xC00000B5)
#define STATUS_INVALID_IMAGE_FORMAT     ((NTSTATUS)0xC000007B)
#define STATUS_DLL_NOT_FOUND            ((NTSTATUS)0xC0000135)
#define STATUS_ENTRYPOINT_NOT_FOUND     ((NTSTATUS)0xC0000139)
#define STATUS_NOT_SUPPORTED            ((NTSTATUS)0xC00000BB)
#define STATUS_CANCELLED                ((NTSTATUS)0xC0000120)
#define STATUS_NOT_FOUND                ((NTSTATUS)0xC0000225)
#define STATUS_INVALID_HANDLE           ((NTSTATUS)0xC0000008)
#define STATUS_NO_SUCH_FILE             ((NTSTATUS)0xC000000F)
#define STATUS_END_OF_FILE              ((NTSTATUS)0xC0000011)
#define STATUS_NO_MEDIA_IN_DEVICE       ((NTSTATUS)0xC0000013)
#define STATUS_ACCESS_DENIED            ((NTSTATUS)0xC0000022)
#define STATUS_DISK_FULL                ((NTSTATUS)0xC000007F)
#define STATUS_MEDIA_WRITE_PROTECTED    ((NTSTATUS)0xC00000A2)
#define STATUS_FILE_IS_A_DIRECTORY      ((NTSTATUS)0xC00000BA)
#define STATUS_DIRECTORY_NOT_EMPTY      ((NTSTATUS)0xC0000101)
#define STATUS_DEVICE_DATA_ERROR        ((NTSTATUS)0xC000009C)
#define STATUS_FILE_CORRUPT_ERROR       ((NTSTATUS)0xC0000102)
#define STATUS_CRC_ERROR                ((NTSTATUS)0xC000003F)
#define STATUS_FILE_TOO_LARGE           ((NTSTATUS)0xC0000904)
#define STATUS_NOT_A_DIRECTORY          ((NTSTATUS)0xC0000103)
#define STATUS_CANNOT_DELETE            ((NTSTATUS)0xC0000121)
#define STATUS_UNRECOGNIZED_VOLUME      ((NTSTATUS)0xC000014F)
#define STATUS_IO_DEVICE_ERROR          ((NTSTATUS)0xC0000185)
#define STATUS_OBJECT_NAME_EXISTS       ((NTSTATUS)0x40000000)

/* ------------------------------------------------------------ lists */
typedef struct _LIST_ENTRY {
    struct _LIST_ENTRY *Flink;
    struct _LIST_ENTRY *Blink;
} LIST_ENTRY, *PLIST_ENTRY;

FORCEINLINE VOID InitializeListHead(PLIST_ENTRY h) { h->Flink = h->Blink = h; }
FORCEINLINE BOOLEAN IsListEmpty(const LIST_ENTRY *h) { return h->Flink == h; }

FORCEINLINE BOOLEAN RemoveEntryList(PLIST_ENTRY e)
{
    PLIST_ENTRY f = e->Flink, b = e->Blink;
    b->Flink = f;
    f->Blink = b;
    e->Flink = e->Blink = e;
    return f == b;
}

FORCEINLINE PLIST_ENTRY RemoveHeadList(PLIST_ENTRY h)
{
    PLIST_ENTRY e = h->Flink;
    RemoveEntryList(e);
    return e;
}

FORCEINLINE VOID InsertTailList(PLIST_ENTRY h, PLIST_ENTRY e)
{
    PLIST_ENTRY b = h->Blink;
    e->Flink = h;
    e->Blink = b;
    b->Flink = e;
    h->Blink = e;
}

FORCEINLINE VOID InsertHeadList(PLIST_ENTRY h, PLIST_ENTRY e)
{
    PLIST_ENTRY f = h->Flink;
    e->Flink = f;
    e->Blink = h;
    f->Blink = e;
    h->Flink = e;
}

/* ------------------------------------------------------------ strings */
typedef struct _UNICODE_STRING {
    USHORT Length;              /* bytes, excluding terminator */
    USHORT MaximumLength;
    PWSTR  Buffer;
} UNICODE_STRING, *PUNICODE_STRING;
typedef const UNICODE_STRING *PCUNICODE_STRING;

#define RTL_CONSTANT_STRING(s) { sizeof(s) - sizeof((s)[0]), sizeof(s), (PWSTR)(s) }

#endif
