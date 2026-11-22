/*
 * ldr.h - the program loader (kernel/ldr). Apex programs are PE32 images
 * (.EXE files, built as DLLs so they can be relocated) that import what they
 * use from "apexos.dll": the kernel's own functions and variables, from the
 * table tools/mkexports.py generates. Like NT's Ldr, but for programs that
 * still run in kernel mode on the desktop thread (there is no user mode yet).
 */
#pragma once

typedef struct _LDR_EXPORT { PCSTR Name; PVOID Address; } LDR_EXPORT;
extern const LDR_EXPORT LdrExports[];
extern const ULONG LdrExportCount;

/* what a program's entry point gets: it runs every time the program is started */
#define APEX_PROGRAM_VERSION 1
typedef struct _APEX_PROGRAM_ARGS {
    ULONG Size;
    ULONG Version;
    PCWSTR ImagePath;           /* C:\Program Files\...\WRITE.EXE */
    PCWSTR Folder;              /* the folder it is in (no trailing backslash) */
    PCWSTR Document;            /* a file to open, or NULL */
    PVOID ImageBase;
    BOOLEAN FirstRun;           /* TRUE the first time since it was loaded */
    BOOLEAN Elevated;           /* "Run as administrator" */
} APEX_PROGRAM_ARGS, *PAPEX_PROGRAM_ARGS;
typedef NTSTATUS (*PAPEX_PROGRAM_ENTRY)(PAPEX_PROGRAM_ARGS Args);

/* loads the image (once per path), resolves its imports and relocations; Error explains a failure */
NTSTATUS LdrLoadProgram(PCWSTR Path, PVOID *Base, PAPEX_PROGRAM_ENTRY *Entry, BOOLEAN *FirstRun, PCHAR Error, ULONG ErrorSize);
PVOID    LdrFindExport(PCSTR Name);
VOID     LdrUnloadProgram(PVOID Base);       /* frees it; the next start loads it again */
