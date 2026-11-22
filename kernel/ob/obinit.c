/*
 * obinit.c - Object Manager: typed, reference-counted, named kernel objects
 * living in a hierarchical namespace rooted at "\".
 *
 *   \ObjectTypes   one object per type (Type, Directory, SymbolicLink, Driver, Device ...)
 *   \Driver        driver objects
 *   \Device        device objects
 *   \GLOBAL??      DOS device names (symbolic links), e.g. \GLOBAL??\C: later on
 */
#include "../inc/apex.h"

POBJECT_TYPE ObTypeObjectType;
POBJECT_TYPE ObDirectoryObjectType;
POBJECT_TYPE ObSymbolicLinkObjectType;
POBJECT_DIRECTORY ObpRootDirectory;
static POBJECT_DIRECTORY ObpTypeDirectory;
static ULONG ObpTypeCount;
static FAST_MUTEX ObpLock;
static BOOLEAN ObpLockReady;

static VOID ObpAcquire(VOID) { if (ObpLockReady) ExAcquireFastMutex(&ObpLock); }
static VOID ObpRelease(VOID) { if (ObpLockReady) ExReleaseFastMutex(&ObpLock); }

/* split "\A\B\C" into parent path "\A\B" and leaf "C" */
static PCWSTR ObpLeaf(PCWSTR Path)
{
    PCWSTR leaf = Path;
    for (PCWSTR p = Path; *p; p++)
        if (*p == '\\') leaf = p + 1;
    return leaf;
}

static POBJECT_HEADER ObpFindInDirectory(POBJECT_DIRECTORY Dir, PCWSTR Name, SIZE_T Len)
{
    for (PLIST_ENTRY e = Dir->Entries.Flink; e != &Dir->Entries; e = e->Flink) {
        POBJECT_HEADER h = CONTAINING_RECORD(e, OBJECT_HEADER, DirectoryEntry);
        if (h->Name.Length / 2 == Len && _wcsnicmp(h->Name.Buffer, Name, Len) == 0)
            return h;
    }
    return NULL;
}

/* Resolve a path. If ParentOnly, resolve everything but the last component.
 * If Remaining is given, the walk stops at an object whose type is a parse
 * stop (a device) and the unresolved tail of the path is copied out. */
static NTSTATUS ObpLookup(PCWSTR Path, BOOLEAN ParentOnly, PVOID *Out, int Depth,
                          PWCHAR Remaining, ULONG RemainingChars)
{
    if (!Path || Path[0] != '\\') return STATUS_OBJECT_NAME_INVALID;
    if (Depth > 8) return STATUS_OBJECT_PATH_NOT_FOUND;

    PVOID cur = ObpRootDirectory;
    PCWSTR p = Path + 1;
    PCWSTR end = Path + wcslen(Path);
    PCWSTR stop = ParentOnly ? ObpLeaf(Path) - 1 : end;
    if (stop < p) stop = p;
    if (Remaining && RemainingChars) Remaining[0] = 0;

    while (p < stop && *p) {
        PCWSTR q = p;
        while (q < stop && *q != '\\') q++;
        POBJECT_HEADER ch = OBJECT_TO_OBJECT_HEADER(cur);
        if (ch->Type != ObDirectoryObjectType) return STATUS_OBJECT_PATH_NOT_FOUND;
        POBJECT_HEADER h = ObpFindInDirectory((POBJECT_DIRECTORY)cur, p, q - p);
        if (!h) return ParentOnly ? STATUS_OBJECT_PATH_NOT_FOUND : STATUS_OBJECT_NAME_NOT_FOUND;
        PVOID body = &h->Body;
        if (h->Type == ObSymbolicLinkObjectType) {
            /* reparse: target + remaining path */
            POBJECT_SYMBOLIC_LINK l = body;
            WCHAR buf[260];
            SIZE_T tl = l->Target.Length / 2;
            SIZE_T rest = (SIZE_T)(end - q);
            if (tl + rest >= ARRAYSIZE(buf)) return STATUS_OBJECT_NAME_INVALID;
            memcpy(buf, l->Target.Buffer, tl * 2);
            memcpy(buf + tl, q, rest * 2);
            buf[tl + rest] = 0;
            return ObpLookup(buf, ParentOnly, Out, Depth + 1, Remaining, RemainingChars);
        }
        if (Remaining && !ParentOnly && h->Type && h->Type->ParseStop) {
            SIZE_T rest = (SIZE_T)(end - q);
            if (rest >= RemainingChars) return STATUS_OBJECT_NAME_INVALID;
            memcpy(Remaining, q, rest * 2);
            Remaining[rest] = 0;
            *Out = body;
            return STATUS_SUCCESS;
        }
        cur = body;
        p = (*q == '\\') ? q + 1 : q;
    }
    *Out = cur;
    return STATUS_SUCCESS;
}

static PVOID ObpAllocate(POBJECT_TYPE Type, PCWSTR Leaf, ULONG BodySize)
{
    SIZE_T nameLen = Leaf ? wcslen(Leaf) : 0;
    ULONG total = FIELD_OFFSET(OBJECT_HEADER, Body) + ALIGN_UP(BodySize, 8) + (nameLen + 1) * 2;
    POBJECT_HEADER h = ExAllocatePoolZero(NonPagedPool, total, 'jbO ');
    if (!h) return NULL;
    h->PointerCount = 1;
    h->Type = Type;
    h->Signature = OBJECT_HEADER_SIGNATURE;
    InitializeListHead(&h->DirectoryEntry);
    if (Leaf) {
        PWSTR nb = (PWSTR)((PUCHAR)&h->Body + ALIGN_UP(BodySize, 8));
        memcpy(nb, Leaf, nameLen * 2);
        nb[nameLen] = 0;
        h->Name.Buffer = nb;
        h->Name.Length = (USHORT)(nameLen * 2);
        h->Name.MaximumLength = (USHORT)((nameLen + 1) * 2);
    }
    if (Type) Type->TotalNumberOfObjects++;
    return &h->Body;
}

NTSTATUS ObCreateObject(POBJECT_TYPE Type, PCWSTR Name, ULONG BodySize, PVOID *ObjectOut)
{
    POBJECT_DIRECTORY parent = NULL;
    PCWSTR leaf = NULL;
    ObpAcquire();
    if (Name) {
        NTSTATUS st = ObpLookup(Name, TRUE, (PVOID *)&parent, 0, NULL, 0);
        if (!NT_SUCCESS(st)) { ObpRelease(); return st; }
        if (OBJECT_TO_OBJECT_HEADER(parent)->Type != ObDirectoryObjectType) { ObpRelease(); return STATUS_OBJECT_PATH_NOT_FOUND; }
        leaf = ObpLeaf(Name);
        if (ObpFindInDirectory(parent, leaf, wcslen(leaf))) { ObpRelease(); return STATUS_OBJECT_NAME_COLLISION; }
    }
    PVOID body = ObpAllocate(Type, leaf, BodySize);
    if (!body) { ObpRelease(); return STATUS_INSUFFICIENT_RESOURCES; }
    if (parent) {
        POBJECT_HEADER h = OBJECT_TO_OBJECT_HEADER(body);
        h->Directory = parent;
        h->PointerCount++;                    /* the directory's reference (permanent) */
        InsertTailList(&parent->Entries, &h->DirectoryEntry);
        parent->Count++;
    }
    ObpRelease();
    *ObjectOut = body;
    return STATUS_SUCCESS;
}

LONG ObReferenceObject(PVOID Object)
{
    return __atomic_add_fetch(&OBJECT_TO_OBJECT_HEADER(Object)->PointerCount, 1, __ATOMIC_SEQ_CST);
}

LONG ObDereferenceObject(PVOID Object)
{
    POBJECT_HEADER h = OBJECT_TO_OBJECT_HEADER(Object);
    LONG n = __atomic_sub_fetch(&h->PointerCount, 1, __ATOMIC_SEQ_CST);
    if (n == 0) {
        if (h->Type && h->Type->DeleteProcedure)
            h->Type->DeleteProcedure(Object);
        if (h->Type) h->Type->TotalNumberOfObjects--;
        h->Signature = 0;
        ExFreePool(h);
    }
    return n;
}

NTSTATUS ObReferenceObjectByName(PCWSTR Name, POBJECT_TYPE Type, PVOID *ObjectOut)
{
    PVOID obj;
    ObpAcquire();
    NTSTATUS st = ObpLookup(Name, FALSE, &obj, 0, NULL, 0);
    if (NT_SUCCESS(st)) {
        if (Type && OBJECT_TO_OBJECT_HEADER(obj)->Type != Type)
            st = STATUS_OBJECT_TYPE_MISMATCH;
        else {
            ObReferenceObject(obj);
            *ObjectOut = obj;
        }
    }
    ObpRelease();
    return st;
}

NTSTATUS ObReferenceObjectByPath(PCWSTR Name, PVOID *ObjectOut, PWCHAR Remaining, ULONG RemainingChars)
{
    PVOID obj;
    ObpAcquire();
    NTSTATUS st = ObpLookup(Name, FALSE, &obj, 0, Remaining, RemainingChars);
    if (NT_SUCCESS(st)) {
        ObReferenceObject(obj);
        *ObjectOut = obj;
    }
    ObpRelease();
    return st;
}

NTSTATUS ObDeleteObjectName(PCWSTR Name)
{
    POBJECT_DIRECTORY parent;
    ObpAcquire();
    NTSTATUS st = ObpLookup(Name, TRUE, (PVOID *)&parent, 0, NULL, 0);
    POBJECT_HEADER h = NULL;
    if (NT_SUCCESS(st)) {
        PCWSTR leaf = ObpLeaf(Name);
        h = ObpFindInDirectory(parent, leaf, wcslen(leaf));
        if (!h) st = STATUS_OBJECT_NAME_NOT_FOUND;
        else {
            RemoveEntryList(&h->DirectoryEntry);
            parent->Count--;
            h->Directory = NULL;
        }
    }
    ObpRelease();
    if (h) ObDereferenceObject(&h->Body);   /* drop the directory's reference */
    return st;
}

/* ------------------------------------------------------------ handles */
#define OB_MAX_HANDLES 1024
static PVOID ObpHandleTable[OB_MAX_HANDLES];

NTSTATUS ObInsertHandle(PVOID Object, PHANDLE Handle)
{
    ULONG f = KiDisableInterrupts();
    for (ULONG i = 1; i < OB_MAX_HANDLES; i++) {
        if (!ObpHandleTable[i]) {
            ObpHandleTable[i] = Object;
            KiRestoreInterrupts(f);
            OBJECT_TO_OBJECT_HEADER(Object)->HandleCount++;
            *Handle = (HANDLE)(ULONG_PTR)(i * 4);
            return STATUS_SUCCESS;
        }
    }
    KiRestoreInterrupts(f);
    return STATUS_INSUFFICIENT_RESOURCES;
}

NTSTATUS ObReferenceObjectByHandle(HANDLE Handle, POBJECT_TYPE Type, PVOID *Object)
{
    ULONG i = (ULONG_PTR)Handle / 4;
    if (i == 0 || i >= OB_MAX_HANDLES) return STATUS_INVALID_HANDLE;
    ULONG f = KiDisableInterrupts();
    PVOID o = ObpHandleTable[i];
    if (o) ObReferenceObject(o);
    KiRestoreInterrupts(f);
    if (!o) return STATUS_INVALID_HANDLE;
    if (Type && ObGetObjectType(o) != Type) { ObDereferenceObject(o); return STATUS_OBJECT_TYPE_MISMATCH; }
    *Object = o;
    return STATUS_SUCCESS;
}

NTSTATUS ZwClose(HANDLE Handle)
{
    ULONG i = (ULONG_PTR)Handle / 4;
    if (i == 0 || i >= OB_MAX_HANDLES) return STATUS_INVALID_HANDLE;
    ULONG f = KiDisableInterrupts();
    PVOID o = ObpHandleTable[i];
    ObpHandleTable[i] = NULL;
    KiRestoreInterrupts(f);
    if (!o) return STATUS_INVALID_HANDLE;
    OBJECT_TO_OBJECT_HEADER(o)->HandleCount--;
    ObDereferenceObject(o);
    return STATUS_SUCCESS;
}

POBJECT_TYPE ObGetObjectType(PVOID Object) { return OBJECT_TO_OBJECT_HEADER(Object)->Type; }
PUNICODE_STRING ObGetObjectName(PVOID Object) { return &OBJECT_TO_OBJECT_HEADER(Object)->Name; }

NTSTATUS ObCreateDirectory(PCWSTR Name, POBJECT_DIRECTORY *DirOut)
{
    POBJECT_DIRECTORY d;
    NTSTATUS st = ObCreateObject(ObDirectoryObjectType, Name, sizeof(OBJECT_DIRECTORY), (PVOID *)&d);
    if (!NT_SUCCESS(st)) return st;
    InitializeListHead(&d->Entries);
    if (DirOut) *DirOut = d;
    return STATUS_SUCCESS;
}

NTSTATUS ObCreateSymbolicLink(PCWSTR LinkName, PCWSTR Target)
{
    POBJECT_SYMBOLIC_LINK l;
    NTSTATUS st = ObCreateObject(ObSymbolicLinkObjectType, LinkName, sizeof(*l), (PVOID *)&l);
    if (!NT_SUCCESS(st)) return st;
    UNICODE_STRING t;
    RtlInitUnicodeString(&t, Target);
    return RtlDuplicateUnicodeString(&t, &l->Target);
}

NTSTATUS ObCreateObjectType(PCWSTR Name, OB_DELETE_METHOD Delete, POBJECT_TYPE *TypeOut)
{
    WCHAR path[64] = L"\\ObjectTypes\\";
    SIZE_T base = wcslen(path), n = wcslen(Name);
    if (base + n >= ARRAYSIZE(path)) return STATUS_INVALID_PARAMETER;
    memcpy(path + base, Name, (n + 1) * 2);
    POBJECT_TYPE t;
    NTSTATUS st = ObCreateObject(ObTypeObjectType, path, sizeof(OBJECT_TYPE), (PVOID *)&t);
    if (!NT_SUCCESS(st)) return st;
    memcpy(t->NameBuffer, Name, MIN(n, 31) * 2);
    RtlInitUnicodeString(&t->Name, t->NameBuffer);
    t->Index = ++ObpTypeCount;
    t->DeleteProcedure = Delete;
    *TypeOut = t;
    return STATUS_SUCCESS;
}

NTSTATUS ObEnumerateDirectory(PCWSTR DirectoryName, POB_ENUM_CALLBACK Callback, PVOID Context)
{
    PVOID dir;
    ObpAcquire();
    NTSTATUS st = ObpLookup(DirectoryName, FALSE, &dir, 0, NULL, 0);
    if (NT_SUCCESS(st) && OBJECT_TO_OBJECT_HEADER(dir)->Type != ObDirectoryObjectType)
        st = STATUS_OBJECT_TYPE_MISMATCH;
    if (NT_SUCCESS(st)) {
        POBJECT_DIRECTORY d = dir;
        for (PLIST_ENTRY e = d->Entries.Flink; e != &d->Entries; e = e->Flink) {
            POBJECT_HEADER h = CONTAINING_RECORD(e, OBJECT_HEADER, DirectoryEntry);
            if (!Callback(&h->Body, &h->Name, h->Type, Context)) break;
        }
    }
    ObpRelease();
    return st;
}

VOID ObInitSystem(VOID)
{
    /* bootstrap: the root directory and the three base types are built by hand */
    ObpRootDirectory = ObpAllocate(NULL, L"", sizeof(OBJECT_DIRECTORY));
    InitializeListHead(&ObpRootDirectory->Entries);
    ObTypeObjectType = ObpAllocate(NULL, NULL, sizeof(OBJECT_TYPE));
    ObDirectoryObjectType = ObpAllocate(NULL, NULL, sizeof(OBJECT_TYPE));
    OBJECT_TO_OBJECT_HEADER(ObpRootDirectory)->Type = ObDirectoryObjectType;
    OBJECT_TO_OBJECT_HEADER(ObTypeObjectType)->Type = ObTypeObjectType;
    OBJECT_TO_OBJECT_HEADER(ObDirectoryObjectType)->Type = ObTypeObjectType;

    ObCreateDirectory(L"\\ObjectTypes", &ObpTypeDirectory);

    /* give the bootstrap types names and file them under \ObjectTypes */
    struct { POBJECT_TYPE t; PCWSTR n; } boot[] = {
        { ObTypeObjectType, L"Type" }, { ObDirectoryObjectType, L"Directory" } };
    for (int i = 0; i < 2; i++) {
        POBJECT_TYPE t = boot[i].t;
        SIZE_T n = wcslen(boot[i].n);
        memcpy(t->NameBuffer, boot[i].n, (n + 1) * 2);
        RtlInitUnicodeString(&t->Name, t->NameBuffer);
        t->Index = ++ObpTypeCount;
        POBJECT_HEADER h = OBJECT_TO_OBJECT_HEADER(t);
        h->Name = t->Name;
        h->Directory = ObpTypeDirectory;
        InsertTailList(&ObpTypeDirectory->Entries, &h->DirectoryEntry);
        ObpTypeDirectory->Count++;
    }
    ObCreateObjectType(L"SymbolicLink", NULL, &ObSymbolicLinkObjectType);

    ObCreateDirectory(L"\\Driver", NULL);
    ObCreateDirectory(L"\\Device", NULL);
    ObCreateDirectory(L"\\GLOBAL??", NULL);
    ObCreateDirectory(L"\\KernelObjects", NULL);
    ObCreateSymbolicLink(L"\\DosDevices", L"\\GLOBAL??");

    ExInitializeFastMutex(&ObpLock);
    ObpLockReady = TRUE;
    DbgPrint("Ob: object namespace initialized (%u types)\n", ObpTypeCount);
}
