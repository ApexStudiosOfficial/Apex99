/*
 * arch.h - x86 / x86-64 intrinsics (port I/O, control registers, flags).
 * NT exposes port I/O through READ_PORT_UCHAR & co.; those are provided here
 * as inline functions over the raw in/out instructions.
 */
#ifndef _ARCH_H_
#define _ARCH_H_

FORCEINLINE UCHAR __inbyte(USHORT p) { UCHAR v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(p)); return v; }
FORCEINLINE USHORT __inword(USHORT p) { USHORT v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(p)); return v; }
FORCEINLINE ULONG __indword(USHORT p) { ULONG v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(p)); return v; }
FORCEINLINE VOID __outbyte(USHORT p, UCHAR v) { __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(p)); }
FORCEINLINE VOID __outword(USHORT p, USHORT v) { __asm__ volatile("outw %0, %1" :: "a"(v), "Nd"(p)); }
FORCEINLINE VOID __outdword(USHORT p, ULONG v) { __asm__ volatile("outl %0, %1" :: "a"(v), "Nd"(p)); }

#define READ_PORT_UCHAR(p)      __inbyte((USHORT)(ULONG_PTR)(p))
#define READ_PORT_USHORT(p)     __inword((USHORT)(ULONG_PTR)(p))
#define READ_PORT_ULONG(p)      __indword((USHORT)(ULONG_PTR)(p))
#define WRITE_PORT_UCHAR(p, v)  __outbyte((USHORT)(ULONG_PTR)(p), (UCHAR)(v))
#define WRITE_PORT_USHORT(p, v) __outword((USHORT)(ULONG_PTR)(p), (USHORT)(v))
#define WRITE_PORT_ULONG(p, v)  __outdword((USHORT)(ULONG_PTR)(p), (ULONG)(v))

#define READ_REGISTER_ULONG(a)      (*(volatile ULONG *)(a))
#define WRITE_REGISTER_ULONG(a, v)  (*(volatile ULONG *)(a) = (v))
#define READ_REGISTER_USHORT(a)     (*(volatile USHORT *)(a))
#define WRITE_REGISTER_USHORT(a, v) (*(volatile USHORT *)(a) = (v))
#define READ_REGISTER_UCHAR(a)      (*(volatile UCHAR *)(a))
#define WRITE_REGISTER_UCHAR(a, v)  (*(volatile UCHAR *)(a) = (v))

FORCEINLINE VOID _disable(void) { __asm__ volatile("cli" ::: "memory"); }
FORCEINLINE VOID _enable(void) { __asm__ volatile("sti" ::: "memory"); }
FORCEINLINE VOID __halt(void) { __asm__ volatile("hlt"); }
FORCEINLINE VOID YieldProcessor(void) { __asm__ volatile("pause"); }

#ifdef __x86_64__
FORCEINLINE ULONG __readeflags(void)
{
    unsigned long long f;
    __asm__ volatile("pushfq; popq %0" : "=r"(f) :: "memory");
    return (ULONG)f;
}
FORCEINLINE VOID __writeeflags(ULONG f) { __asm__ volatile("pushq %0; popfq" :: "r"((unsigned long long)f) : "memory", "cc"); }
#define APEX_CR_READ(n) { unsigned long long v; __asm__ volatile("mov %%cr" #n ", %0" : "=r"(v)); return v; }
#define APEX_CR_WRITE(n) { __asm__ volatile("mov %0, %%cr" #n :: "r"((unsigned long long)v) : "memory"); }
#else
FORCEINLINE ULONG __readeflags(void)
{
    ULONG f;
    __asm__ volatile("pushfl; popl %0" : "=r"(f) :: "memory");
    return f;
}
FORCEINLINE VOID __writeeflags(ULONG f) { __asm__ volatile("pushl %0; popfl" :: "r"(f) : "memory", "cc"); }
#define APEX_CR_READ(n) { ULONG v; __asm__ volatile("mov %%cr" #n ", %0" : "=r"(v)); return v; }
#define APEX_CR_WRITE(n) { __asm__ volatile("mov %0, %%cr" #n :: "r"(v) : "memory"); }
#endif

/* save flags + cli / restore: the "interrupt spinlock" on a uniprocessor */
FORCEINLINE ULONG KiDisableInterrupts(void) { ULONG f = __readeflags(); _disable(); return f; }
FORCEINLINE VOID KiRestoreInterrupts(ULONG f) { if (f & 0x200) _enable(); }

/* CR3 holds a physical address, below 4 GB on both architectures */
FORCEINLINE ULONG_PTR __readcr0(void) APEX_CR_READ(0)
FORCEINLINE ULONG_PTR __readcr2(void) APEX_CR_READ(2)
FORCEINLINE ULONG_PTR __readcr3(void) APEX_CR_READ(3)
FORCEINLINE ULONG_PTR __readcr4(void) APEX_CR_READ(4)
FORCEINLINE VOID __writecr0(ULONG_PTR v) APEX_CR_WRITE(0)
FORCEINLINE VOID __writecr3(ULONG_PTR v) APEX_CR_WRITE(3)
FORCEINLINE VOID __writecr4(ULONG_PTR v) APEX_CR_WRITE(4)
FORCEINLINE VOID __invlpg(PVOID a) { __asm__ volatile("invlpg (%0)" :: "r"(a) : "memory"); }

FORCEINLINE VOID __cpuid(ULONG r[4], ULONG leaf)
{
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}

FORCEINLINE ULONGLONG __rdtsc(void)
{
    ULONG lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((ULONGLONG)hi << 32) | lo;
}

#endif
