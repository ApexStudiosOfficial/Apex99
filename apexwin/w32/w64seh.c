/*
 * w64seh.c - exceptions for 64-bit Windows programs (x86-64 only).
 *
 * x64 Windows has no exception chain on the stack: every function that isn't a leaf has an
 * entry in its image's function table (.pdata) whose unwind codes say how to undo its prolog.
 * The dispatcher walks the stack with those (RtlVirtualUnwind), asks each frame's language
 * handler, and RtlUnwindEx unwinds to the frame that takes the exception. On top of that:
 * __C_specific_handler (__try/__except/__finally), the Visual C++ frame handlers
 * (__CxxFrameHandler3 and the compressed __CxxFrameHandler4), _CxxThrowException, and what
 * MinGW's GCC needs for its own C++ exceptions (RtlUnwindEx, RtlVirtualUnwind, RtlLookupFunctionEntry).
 *
 * ApexOS's own Win32 code (in the kernel) has no unwind tables; frames in it are walked by
 * their frame pointers (it is built with them) until the program's code is reached again.
 */
#include "crt.h"

#ifdef __x86_64__

/* ------------------------------------------------------------ tables */
typedef struct { DWORD BeginAddress, EndAddress, UnwindData; } RUNTIME_FUNCTION, *PRUNTIME_FUNCTION;

typedef struct {
    ULONG_PTR ControlPc, ImageBase;
    PRUNTIME_FUNCTION FunctionEntry;
    ULONG_PTR EstablisherFrame, TargetIp;
    PCONTEXT ContextRecord;
    PVOID LanguageHandler, HandlerData;
    PVOID HistoryTable;
    DWORD ScopeIndex, Fill0;
} DISPATCHER_CONTEXT, *PDISPATCHER_CONTEXT;

typedef DWORD (WINAPI *LANGUAGE_HANDLER)(PEXCEPTION_RECORD, ULONG_PTR, PCONTEXT, PDISPATCHER_CONTEXT);

#define UNW_FLAG_NHANDLER   0
#define UNW_FLAG_EHANDLER   1
#define UNW_FLAG_UHANDLER   2
#define UNW_FLAG_CHAININFO  4

enum { UWOP_PUSH_NONVOL, UWOP_ALLOC_LARGE, UWOP_ALLOC_SMALL, UWOP_SET_FPREG, UWOP_SAVE_NONVOL, UWOP_SAVE_NONVOL_FAR,
       UWOP_EPILOG, UWOP_SPARE, UWOP_SAVE_XMM128, UWOP_SAVE_XMM128_FAR, UWOP_PUSH_MACHFRAME };

typedef struct { BYTE VersionFlags, SizeOfProlog, CountOfCodes, FrameRegOff; USHORT Codes[1]; } UNWIND_INFO;
/* a 32-bit operand kept in two unwind code slots, low half first */
static ULONG Codes32(const UNWIND_INFO *u, int i) { return u->Codes[i] | ((ULONG)u->Codes[i + 1] << 16); }

/* asm (amd64/w32entry.asm) */
VOID W32Continue(PCONTEXT Ctx) DECLSPEC_NORETURN;
VOID W64CaptureContext(PCONTEXT Ctx);
DWORD W32CallHandler(PVOID Handler, PEXCEPTION_RECORD Rec, PVOID Frame, PCONTEXT Ctx, PVOID Dispatcher);
ULONG_PTR W64CallFunclet(PVOID Funclet, ULONG_PTR Frame);
VOID W64CallThis(PVOID Fn, PVOID This);
VOID W64CallThis2(PVOID Fn, PVOID This, PVOID Arg, ULONG_PTR Arg2);
LONG W64CallFilter(PVOID Filter, PEXCEPTION_POINTERS Ptrs, ULONG_PTR Frame);
VOID W64CallTermination(PVOID Handler, ULONG_PTR Abnormal, ULONG_PTR Frame);
PVOID W64CallConsolidate(PVOID Callback, PEXCEPTION_RECORD Rec);
VOID WINAPI ntdll_RtlUnwindEx(ULONG_PTR TargetFrame, ULONG_PTR TargetIp, PEXCEPTION_RECORD Rec, ULONG_PTR ReturnValue,
                              PCONTEXT Original, PVOID History);

VOID W32Unhandled(PEXCEPTION_RECORD Rec, PCONTEXT Ctx);

/* ------------------------------------------------------------ where code is */
static PW32_MODULE ModuleOf(PW32_PROCESS P, ULONG_PTR Pc)
{
    if (!P) return NULL;
    for (ULONG i = 0; i < P->ModuleCount; i++) {
        PW32_MODULE m = P->Modules[i];
        if (!m->Builtin && Pc >= (ULONG_PTR)m->Base && Pc < (ULONG_PTR)m->Base + m->Size) return m;
    }
    return NULL;
}

static BOOLEAN IsKernelPc(ULONG_PTR Pc) { return (Pc >> 32) == 0xFFFFFFFFu || (Pc >= 0x80000000u && Pc < 0x100000000ull); }

static BOOLEAN Readable(ULONG_PTR Va, ULONG Size)
{
    if (Va >= 0x80000000u) return IsKernelPc(Va);           /* the kernel's own memory */
    return W32IsMapped((ULONG)Va, Size);
}

/* tables added at run time (RtlAddFunctionTable): JIT compilers */
typedef struct _DYNTABLE {
    struct _DYNTABLE *Next;
    PRUNTIME_FUNCTION Table;
    DWORD Count;
    ULONG_PTR Base;
    ULONG Pid;
} DYNTABLE;
static DYNTABLE *DynTables;

static PRUNTIME_FUNCTION SearchTable(PRUNTIME_FUNCTION t, DWORD n, ULONG_PTR Base, ULONG_PTR Pc)
{
    DWORD rva = (DWORD)(Pc - Base);
    LONG lo = 0, hi = (LONG)n - 1;
    while (lo <= hi) {
        LONG mid = (lo + hi) / 2;
        if (rva < t[mid].BeginAddress) hi = mid - 1;
        else if (rva >= t[mid].EndAddress) lo = mid + 1;
        else {
            PRUNTIME_FUNCTION f = &t[mid];
            /* an entry that only points at another (shared unwind data) */
            for (int guard = 0; (f->UnwindData & 1) && guard < 8; guard++) f = (PRUNTIME_FUNCTION)(Base + (f->UnwindData & ~1u));
            return f;
        }
    }
    return NULL;
}

PRUNTIME_FUNCTION WINAPI ntdll_RtlLookupFunctionEntry(ULONG_PTR Pc, PULONG_PTR ImageBase, PVOID History)
{
    UNREFERENCED_PARAMETER(History);
    PW32_PROCESS P = W32CurrentProcess();
    PW32_MODULE m = ModuleOf(P, Pc);
    if (m && m->PdataRva && m->PdataSize >= sizeof(RUNTIME_FUNCTION)) {
        *ImageBase = (ULONG_PTR)m->Base;
        return SearchTable((PRUNTIME_FUNCTION)(m->Base + m->PdataRva), m->PdataSize / sizeof(RUNTIME_FUNCTION), (ULONG_PTR)m->Base, Pc);
    }
    for (DYNTABLE *d = DynTables; d; d = d->Next) {
        if (P && d->Pid != P->Pid) continue;
        PRUNTIME_FUNCTION f = SearchTable(d->Table, d->Count, d->Base, Pc);
        if (f) { *ImageBase = d->Base; return f; }
    }
    *ImageBase = m ? (ULONG_PTR)m->Base : 0;
    return NULL;
}
PRUNTIME_FUNCTION WINAPI kernel32_RtlLookupFunctionEntry(ULONG_PTR Pc, PULONG_PTR ImageBase, PVOID History)
{
    return ntdll_RtlLookupFunctionEntry(Pc, ImageBase, History);
}

BOOLEAN WINAPI ntdll_RtlAddFunctionTable(PRUNTIME_FUNCTION Table, DWORD Count, ULONG_PTR Base)
{
    DYNTABLE *d = ExAllocatePoolZero(NonPagedPool, sizeof(DYNTABLE), 'tD64');
    if (!d) return FALSE;
    PW32_PROCESS P = W32CurrentProcess();
    d->Table = Table; d->Count = Count; d->Base = Base; d->Pid = P ? P->Pid : 0;
    d->Next = DynTables;
    DynTables = d;
    return TRUE;
}
BOOLEAN WINAPI ntdll_RtlDeleteFunctionTable(PRUNTIME_FUNCTION Table)
{
    for (DYNTABLE **pp = &DynTables; *pp; pp = &(*pp)->Next)
        if ((*pp)->Table == Table) { DYNTABLE *d = *pp; *pp = d->Next; ExFreePool(d); return TRUE; }
    return FALSE;
}
BOOLEAN WINAPI ntdll_RtlInstallFunctionTableCallback(ULONG_PTR Id, ULONG_PTR Base, DWORD Length, PVOID Callback, PVOID Context, LPCWSTR Dll)
{
    UNREFERENCED_PARAMETER(Id); UNREFERENCED_PARAMETER(Base); UNREFERENCED_PARAMETER(Length);
    UNREFERENCED_PARAMETER(Callback); UNREFERENCED_PARAMETER(Context); UNREFERENCED_PARAMETER(Dll);
    return TRUE;
}
BOOLEAN WINAPI kernel32_RtlAddFunctionTable(PRUNTIME_FUNCTION t, DWORD n, ULONG_PTR b) { return ntdll_RtlAddFunctionTable(t, n, b); }
BOOLEAN WINAPI kernel32_RtlDeleteFunctionTable(PRUNTIME_FUNCTION t) { return ntdll_RtlDeleteFunctionTable(t); }
BOOLEAN WINAPI kernel32_RtlInstallFunctionTableCallback(ULONG_PTR a, ULONG_PTR b, DWORD c, PVOID d, PVOID e, LPCWSTR f)
{
    return ntdll_RtlInstallFunctionTableCallback(a, b, c, d, e, f);
}

/* ------------------------------------------------------------ RtlVirtualUnwind */
static PULONGLONG Reg(PCONTEXT c, int n) { return &c->Rax + n; }      /* RAX RCX RDX RBX RSP RBP RSI RDI R8..R15 */

/* is Pc in an epilog? Then finish it by hand (what's left: add/lea rsp, pops, ret or jmp) */
static BOOLEAN InEpilog(ULONG_PTR Base, PRUNTIME_FUNCTION f, UNWIND_INFO *ui, ULONG_PTR Pc, PCONTEXT c)
{
    PUCHAR p = (PUCHAR)Pc;
    if (!Readable(Pc, 16)) return FALSE;
    /* add rsp, imm  /  lea rsp, [reg + disp] */
    if ((p[0] & 0xF8) == 0x48 && p[1] == 0x83 && p[2] == 0xC4) p += 4;
    else if ((p[0] & 0xF8) == 0x48 && p[1] == 0x81 && p[2] == 0xC4) p += 7;
    else if ((p[0] & 0xF8) == 0x48 && p[1] == 0x8D) {
        if ((p[2] >> 6) == 1 && ((p[2] >> 3) & 7) == 4) p += 4;
        else if ((p[2] >> 6) == 2 && ((p[2] >> 3) & 7) == 4) p += 7;
        else return FALSE;
        if ((ui->FrameRegOff & 0xF) == 0) return FALSE;
    }
    for (int i = 0; i < 16; i++) {
        if ((*p & 0xF8) == 0x58) { p++; continue; }
        if ((*p & 0xF0) == 0x40 && (p[1] & 0xF8) == 0x58) { p += 2; continue; }
        break;
    }
    BOOLEAN ret = *p == 0xC3 || *p == 0xC2 || (*p == 0xF3 && p[1] == 0xC3);
    BOOLEAN jmp = FALSE;
    if (*p == 0xE9) { LONG d = *(PLONG)(p + 1); ULONG_PTR t = (ULONG_PTR)(p + 5 + d); jmp = t < Base + f->BeginAddress || t >= Base + f->EndAddress; }
    else if (*p == 0xEB) { CHAR d = (CHAR)p[1]; ULONG_PTR t = (ULONG_PTR)(p + 2 + d); jmp = t < Base + f->BeginAddress || t >= Base + f->EndAddress; }
    else if (*p == 0x48 && p[1] == 0xFF && (p[2] & 0x38) == 0x20) jmp = TRUE;
    else if (*p == 0xFF && p[1] == 0x25) jmp = TRUE;
    if (!ret && !jmp) return FALSE;

    /* emulate it */
    p = (PUCHAR)Pc;
    if ((p[0] & 0xF8) == 0x48 && p[1] == 0x83 && p[2] == 0xC4) { c->Rsp += (CHAR)p[3]; p += 4; }
    else if ((p[0] & 0xF8) == 0x48 && p[1] == 0x81 && p[2] == 0xC4) { c->Rsp += *(PLONG)(p + 3); p += 7; }
    else if ((p[0] & 0xF8) == 0x48 && p[1] == 0x8D) {
        int base = (p[2] & 7) + ((p[0] & 1) ? 8 : 0);
        if ((p[2] >> 6) == 1) { c->Rsp = *Reg(c, base) + (CHAR)p[3]; p += 4; }
        else { c->Rsp = *Reg(c, base) + *(PLONG)(p + 3); p += 7; }
    }
    for (int i = 0; i < 16; i++) {
        if ((*p & 0xF8) == 0x58) { *Reg(c, *p & 7) = *(PULONGLONG)c->Rsp; c->Rsp += 8; p++; continue; }
        if ((*p & 0xF0) == 0x40 && (p[1] & 0xF8) == 0x58) { *Reg(c, (p[1] & 7) + ((*p & 1) ? 8 : 0)) = *(PULONGLONG)c->Rsp; c->Rsp += 8; p += 2; continue; }
        break;
    }
    c->Rip = *(PULONGLONG)c->Rsp;
    c->Rsp += 8;
    return TRUE;
}

static int CodeSlots(USHORT Code, int Version)
{
    switch ((Code >> 8) & 0xF) {
    case UWOP_ALLOC_LARGE: return ((Code >> 12) & 0xF) ? 3 : 2;
    case UWOP_SAVE_NONVOL: case UWOP_SAVE_XMM128: return 2;
    case UWOP_EPILOG: return Version >= 2 ? 2 : 1;
    case UWOP_SAVE_NONVOL_FAR: case UWOP_SAVE_XMM128_FAR: return 3;
    default: return 1;
    }
}

PVOID WINAPI ntdll_RtlVirtualUnwind(DWORD Type, ULONG_PTR Base, ULONG_PTR Pc, PRUNTIME_FUNCTION f, PCONTEXT c,
                                    PVOID *HandlerData, PULONG_PTR Frame, PVOID CtxPointers)
{
    UNREFERENCED_PARAMETER(CtxPointers);
    UNWIND_INFO *ui = (UNWIND_INFO *)(Base + f->UnwindData);
    ULONG_PTR prologOffset = Pc - (Base + f->BeginAddress);
    int frameReg = ui->FrameRegOff & 0xF, frameOff = ui->FrameRegOff >> 4;
    *HandlerData = NULL;

    /* the establishing frame: RSP, or the frame register once the prolog has set it */
    *Frame = c->Rsp;
    if (frameReg) {
        BOOLEAN set = TRUE;
        if (prologOffset < ui->SizeOfProlog)
            for (int i = 0; i < ui->CountOfCodes; i += CodeSlots(ui->Codes[i], ui->VersionFlags & 7))
                if (((ui->Codes[i] >> 8) & 0xF) == UWOP_SET_FPREG && prologOffset < (ui->Codes[i] & 0xFF)) set = FALSE;
        if (set) *Frame = *Reg(c, frameReg) - frameOff * 16;
    }

    if (prologOffset >= ui->SizeOfProlog && InEpilog(Base, f, ui, Pc, c)) return NULL;

    for (UNWIND_INFO *cur = ui;;) {
        int version = cur->VersionFlags & 7;
        for (int i = 0; i < cur->CountOfCodes; i += CodeSlots(cur->Codes[i], version)) {
            USHORT code = cur->Codes[i];
            int op = (code >> 8) & 0xF, info = code >> 12;
            if (cur == ui && prologOffset < (ULONG_PTR)(code & 0xFF) && op != UWOP_EPILOG) continue;   /* not done yet */
            ULONG_PTR frame = cur == ui ? *Frame : c->Rsp;
            switch (op) {
            case UWOP_PUSH_NONVOL: *Reg(c, info) = *(PULONGLONG)c->Rsp; c->Rsp += 8; break;
            case UWOP_ALLOC_LARGE:
                if (info) c->Rsp += *(PULONG)&cur->Codes[i + 1];
                else c->Rsp += cur->Codes[i + 1] * 8;
                break;
            case UWOP_ALLOC_SMALL: c->Rsp += info * 8 + 8; break;
            case UWOP_SET_FPREG: c->Rsp = *Reg(c, (cur->FrameRegOff & 0xF)) - (cur->FrameRegOff >> 4) * 16; break;
            case UWOP_SAVE_NONVOL: *Reg(c, info) = *(PULONGLONG)(frame + cur->Codes[i + 1] * 8); break;
            case UWOP_SAVE_NONVOL_FAR: *Reg(c, info) = *(PULONGLONG)(frame + *(PULONG)&cur->Codes[i + 1]); break;
            case UWOP_SAVE_XMM128: c->Xmm[info] = *(M128A *)(frame + cur->Codes[i + 1] * 16); break;
            case UWOP_SAVE_XMM128_FAR: c->Xmm[info] = *(M128A *)(frame + *(PULONG)&cur->Codes[i + 1]); break;
            case UWOP_EPILOG: break;
            case UWOP_PUSH_MACHFRAME: {
                ULONG_PTR sp = c->Rsp + (info ? 8 : 0);
                c->Rip = ((PULONGLONG)sp)[0];
                c->Rsp = ((PULONGLONG)sp)[3];
                return NULL;
            }
            }
        }
        if (!((cur->VersionFlags >> 3) & UNW_FLAG_CHAININFO)) break;
        PRUNTIME_FUNCTION chained = (PRUNTIME_FUNCTION)&cur->Codes[(cur->CountOfCodes + 1) & ~1];
        cur = (UNWIND_INFO *)(Base + chained->UnwindData);
    }
    c->Rip = *(PULONGLONG)c->Rsp;
    c->Rsp += 8;

    int flags = ui->VersionFlags >> 3;
    if (!(flags & Type) || (flags & UNW_FLAG_CHAININFO)) return NULL;
    if (prologOffset < ui->SizeOfProlog) return NULL;
    PULONG h = (PULONG)&ui->Codes[(ui->CountOfCodes + 1) & ~1];
    *HandlerData = h + 1;
    return (PVOID)(Base + *h);
}
PVOID WINAPI kernel32_RtlVirtualUnwind(DWORD Type, ULONG_PTR Base, ULONG_PTR Pc, PRUNTIME_FUNCTION f, PCONTEXT c,
                                       PVOID *Data, PULONG_PTR Frame, PVOID Ptrs)
{
    return ntdll_RtlVirtualUnwind(Type, Base, Pc, f, c, Data, Frame, Ptrs);
}

/* one frame up, whatever kind of code it is; FALSE at the end of the stack */
static BOOLEAN StepFrame(PCONTEXT c, DWORD Type, PVOID *Handler, PVOID *Data, PULONG_PTR Frame,
                         PRUNTIME_FUNCTION *Fe, PULONG_PTR Base, PW32_TEB Teb)
{
    *Handler = NULL; *Data = NULL; *Fe = NULL;
    ULONG_PTR lo = (ULONG_PTR)Teb->StackLimit, hi = (ULONG_PTR)Teb->StackBase;
    if (c->Rip >= 0x80000000u && IsKernelPc(c->Rip)) {
        /* ApexOS's own code: follow the frame pointers back to the program's code */
        int guard = 0;
        while (IsKernelPc(c->Rip) && guard++ < 64) {
            ULONG_PTR bp = c->Rbp;
            if (bp < lo || bp + 16 > hi || (bp & 7)) return FALSE;
            c->Rip = ((PULONGLONG)bp)[1];
            c->Rsp = bp + 16;
            c->Rbp = ((PULONGLONG)bp)[0];
        }
        *Frame = c->Rsp;
        return !IsKernelPc(c->Rip);
    }
    PRUNTIME_FUNCTION f = ntdll_RtlLookupFunctionEntry(c->Rip, Base, NULL);
    if (!f) {
        /* a leaf function: only the return address on the stack */
        if (c->Rsp < lo || c->Rsp + 8 > hi) return FALSE;
        *Frame = c->Rsp;
        c->Rip = *(PULONGLONG)c->Rsp;
        c->Rsp += 8;
        return TRUE;
    }
    *Fe = f;
    *Handler = ntdll_RtlVirtualUnwind(Type, *Base, c->Rip, f, c, Data, Frame, NULL);
    return TRUE;
}

/* ------------------------------------------------------------ catch blocks running (see CxxFindCatch) */
/* A catch funclet runs from inside the unwinder (RunCatch), deep below the frames it unwound. A stack
   walk that leaves the funclet goes on in the function the catch belongs to, as it was when the catch
   started, not through ApexOS's own frames to the dead frames of the original throw. */
typedef struct {
    ULONG_PTR FuncletFrame;         /* RSP in RunCatch: the funclet's frames are below it */
    CONTEXT Parent;                 /* the function the catch belongs to */
    ULONG_PTR ParentFrame;          /* its establisher frame */
    int ParentState;                /* its state once the catch began (the try's first state) */
} ACTIVE_CATCH;
#define MAX_CATCH 16
typedef struct {
    ACTIVE_CATCH C[MAX_CATCH];
    ULONG N;
    PVOID Obj; PVOID Ti; ULONG_PTR TiBase;          /* the exception being handled (for throw;) */
    ULONG_PTR OverrideFrame; int OverrideState;     /* a parent frame walked into from its catch funclet */
} CXX_STATE;
static CXX_STATE *CxxState(VOID)
{
    PW32_THREAD t = W32CurrentThread();
    if (!t) return NULL;
    if (!t->Cxx64) t->Cxx64 = ExAllocatePoolZero(NonPagedPool, sizeof(CXX_STATE), 'xC64');
    return t->Cxx64;
}

/* a walk that just left a catch funclet (into RunCatch's frames) goes on in the catch's own function */
static BOOLEAN LeaveCatch(PCONTEXT c, ULONG_PTR PrevPc, BOOLEAN Pop)
{
    CXX_STATE *cs = CxxState();
    if (!cs || !IsKernelPc(c->Rip) || IsKernelPc(PrevPc)) return FALSE;
    for (LONG i = (LONG)cs->N - 1; i >= 0; i--) {
        if (c->Rsp > cs->C[i].FuncletFrame) continue;
        *c = cs->C[i].Parent;
        cs->OverrideFrame = cs->C[i].ParentFrame;
        cs->OverrideState = cs->C[i].ParentState;
        if (Pop) cs->N = i;
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------ dispatching */
BOOLEAN W64DispatchException(PEXCEPTION_RECORD Rec, PCONTEXT Ctx)
{
    PW32_THREAD t = W32CurrentThread();
    if (!t) return FALSE;
    t->DispatchDepth++;
    PVOID prevCtx = t->W64Ctx;
    t->W64Ctx = Ctx;
    CONTEXT c = *Ctx;
    BOOLEAN skip = FALSE;
    for (int depth = 0; depth < 1024; depth++) {
        if (!c.Rip) break;
        ULONG_PTR pc = c.Rip, base = 0, frame = 0;
        PVOID handler, data;
        PRUNTIME_FUNCTION fe;
        CONTEXT before = c;
        if (!StepFrame(&c, UNW_FLAG_EHANDLER, &handler, &data, &frame, &fe, &base, t->Teb)) break;
        if (skip) { skip = FALSE; handler = NULL; }
        /* out of a catch funclet: its function's own handler isn't asked again (the funclet's was) */
        if (LeaveCatch(&c, pc, FALSE)) skip = TRUE;
        W32LOG("W64: dispatch %08x frame %d: pc %llx -> %llx, frame %llx, handler %p\n", Rec->ExceptionCode, depth, (ULONGLONG)pc, c.Rip, (ULONGLONG)frame, handler);
        if (frame < (ULONG_PTR)t->Teb->StackLimit || frame > (ULONG_PTR)t->Teb->StackBase || (frame & 7)) {
            Rec->ExceptionFlags |= EXCEPTION_STACK_INVALID;
            break;
        }
        if (!handler) continue;
        DISPATCHER_CONTEXT dc;
        memset(&dc, 0, sizeof(dc));
        dc.ControlPc = pc;
        dc.ImageBase = base;
        dc.FunctionEntry = fe;
        dc.EstablisherFrame = frame;
        dc.ContextRecord = &before;
        dc.LanguageHandler = handler;
        dc.HandlerData = data;
        DWORD r = W32CallHandler(handler, Rec, (PVOID)frame, Ctx, &dc);
        if (r == ExceptionContinueExecution) {
            if (Rec->ExceptionFlags & EXCEPTION_NONCONTINUABLE) break;
            t->DispatchDepth--;
            t->W64Ctx = prevCtx;
            return TRUE;
        }
        if (r == ExceptionNestedException) Rec->ExceptionFlags |= EXCEPTION_NESTED_CALL;
        else if (r != ExceptionContinueSearch) break;
    }
    t->DispatchDepth--;
    t->W64Ctx = prevCtx;
    return FALSE;
}

/* RtlUnwindEx: Ctx is where it was called from (the asm entry captures it) */
VOID W64UnwindEx(ULONG_PTR TargetFrame, ULONG_PTR TargetIp, PEXCEPTION_RECORD Rec, ULONG_PTR ReturnValue, PCONTEXT Ctx)
{
    PW32_THREAD t = W32CurrentThread();
    EXCEPTION_RECORD local;
    if (!Rec) {
        memset(&local, 0, sizeof(local));
        local.ExceptionCode = 0xC0000027;              /* STATUS_UNWIND */
        local.ExceptionAddress = (PVOID)Ctx->Rip;
        Rec = &local;
    }
    Rec->ExceptionFlags |= EXCEPTION_UNWINDING;
    if (!TargetFrame) Rec->ExceptionFlags |= EXCEPTION_EXIT_UNWIND;
    /* called from a language handler (ApexOS code, no unwind tables): unwind from where the exception
       being dispatched happened, so every frame's registers come back right */
    CONTEXT c = (IsKernelPc(Ctx->Rip) && t && t->W64Ctx) ? *(PCONTEXT)t->W64Ctx : *Ctx;
    for (int depth = 0; depth < 1024 && t; depth++) {
        ULONG_PTR pc = c.Rip, base = 0, frame = 0;
        PVOID handler, data;
        PRUNTIME_FUNCTION fe;
        CONTEXT before = c;
        if (!StepFrame(&c, UNW_FLAG_UHANDLER, &handler, &data, &frame, &fe, &base, t->Teb)) break;
        W32LOG("W64: unwind frame %d: pc %llx -> %llx, frame %llx (target %llx), handler %p\n", depth, (ULONGLONG)pc, c.Rip, (ULONGLONG)frame, (ULONGLONG)TargetFrame, handler);
        if (TargetFrame && frame > TargetFrame) break;               /* passed it: the target isn't on the stack */
        if (frame == TargetFrame) Rec->ExceptionFlags |= EXCEPTION_TARGET_UNWIND;
        if (handler) {
            DISPATCHER_CONTEXT dc;
            memset(&dc, 0, sizeof(dc));
            dc.ControlPc = pc;
            dc.ImageBase = base;
            dc.FunctionEntry = fe;
            dc.EstablisherFrame = frame;
            dc.TargetIp = TargetIp;
            dc.ContextRecord = &before;
            dc.LanguageHandler = handler;
            dc.HandlerData = data;
            W32CallHandler(handler, Rec, (PVOID)frame, &before, &dc);
        }
        if (frame == TargetFrame) { c = before; break; }             /* the target frame stays */
        LeaveCatch(&c, pc, TRUE);
    }
    Rec->ExceptionFlags &= ~(EXCEPTION_UNWINDING | EXCEPTION_TARGET_UNWIND);
    if (t) { t->DispatchDepth = 0; t->W64Ctx = NULL; }
    if (Rec->ExceptionCode == STATUS_UNWIND_CONSOLIDATE && Rec->NumberParameters >= 1) {
        /* a C++ catch: the callback runs it and says where to go on */
        if (Rec->NumberParameters < 4) Rec->NumberParameters = 4;
        Rec->ExceptionInformation[3] = (ULONG_PTR)&c;
        c.Rip = (ULONG_PTR)W64CallConsolidate((PVOID)Rec->ExceptionInformation[0], Rec);
    } else {
        c.Rip = TargetIp;
        c.Rax = ReturnValue;
    }
    W32Continue(&c);
}

VOID W32Unhandled(PEXCEPTION_RECORD Rec, PCONTEXT Ctx);

/* RaiseException / RtlRaiseException: Ctx is the caller's (captured by the asm entry) */
VOID W64RaiseException(DWORD Code, DWORD Flags, DWORD Count, const ULONG_PTR *Args, PCONTEXT Ctx)
{
    EXCEPTION_RECORD rec;
    memset(&rec, 0, sizeof(rec));
    rec.ExceptionCode = Code;
    rec.ExceptionFlags = Flags & EXCEPTION_NONCONTINUABLE;
    rec.ExceptionAddress = (PVOID)Ctx->Rip;
    rec.NumberParameters = MIN(Count, (DWORD)EXCEPTION_MAXIMUM_PARAMETERS);
    for (ULONG i = 0; i < rec.NumberParameters && Args; i++) rec.ExceptionInformation[i] = Args[i];
    if (W64DispatchException(&rec, Ctx)) W32Continue(Ctx);
    W32Unhandled(&rec, Ctx);
}
VOID W64RaiseRecord(PEXCEPTION_RECORD Rec, PCONTEXT Ctx)
{
    if (!Rec->ExceptionAddress) Rec->ExceptionAddress = (PVOID)Ctx->Rip;
    if (W64DispatchException(Rec, Ctx)) W32Continue(Ctx);
    W32Unhandled(Rec, Ctx);
}

/* from inside ApexOS (a heap that raises, for example): the context here, walked out by frame pointers */
VOID W32RaiseException(DWORD Code, DWORD Flags, DWORD Count, const ULONG_PTR *Args)
{
    CONTEXT c;
    memset(&c, 0, sizeof(c));
    W64CaptureContext(&c);
    W64RaiseException(Code, Flags, Count, Args, &c);
}

/* ------------------------------------------------------------ __try / __except / __finally */
typedef struct { DWORD Count; struct { DWORD Begin, End, Handler, Jump; } Entry[1]; } SCOPE_TABLE;

DWORD WINAPI msvcrt___C_specific_handler(PEXCEPTION_RECORD Rec, ULONG_PTR Frame, PCONTEXT Ctx, PDISPATCHER_CONTEXT Dc)
{
    SCOPE_TABLE *st = Dc->HandlerData;
    DWORD pc = (DWORD)(Dc->ControlPc - Dc->ImageBase);
    if (!(Rec->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND))) {
        for (DWORD i = Dc->ScopeIndex; i < st->Count; i++) {
            if (pc < st->Entry[i].Begin || pc >= st->Entry[i].End || !st->Entry[i].Jump) continue;
            LONG r;
            if (st->Entry[i].Handler == 1) r = EXCEPTION_EXECUTE_HANDLER;
            else {
                EXCEPTION_POINTERS ep = { Rec, Ctx };
                r = W64CallFilter((PVOID)(Dc->ImageBase + st->Entry[i].Handler), &ep, Frame);
            }
            if (r < 0) return ExceptionContinueExecution;
            if (r == 0) continue;
            ntdll_RtlUnwindEx(Frame, Dc->ImageBase + st->Entry[i].Jump, Rec, Rec->ExceptionCode, Dc->ContextRecord, NULL);
        }
        return ExceptionContinueSearch;
    }
    for (DWORD i = Dc->ScopeIndex; i < st->Count; i++) {
        if (pc < st->Entry[i].Begin || pc >= st->Entry[i].End) continue;
        if (st->Entry[i].Jump) {
            if ((Rec->ExceptionFlags & EXCEPTION_TARGET_UNWIND) && Dc->TargetIp == Dc->ImageBase + st->Entry[i].Jump) break;
            continue;
        }
        Dc->ScopeIndex = i + 1;
        W64CallTermination((PVOID)(Dc->ImageBase + st->Entry[i].Handler), TRUE, Frame);
    }
    return ExceptionContinueSearch;
}
DWORD WINAPI ntdll___C_specific_handler(PEXCEPTION_RECORD r, ULONG_PTR f, PCONTEXT c, PDISPATCHER_CONTEXT d) { return msvcrt___C_specific_handler(r, f, c, d); }

/* ------------------------------------------------------------ Visual C++ exceptions */
#define CXX_MAGIC_LO 0x19930520
#define CXX_MAGIC_HI 0x19930522
#define HT_CONST 1
#define HT_VOLATILE 2
#define HT_REFERENCE 8
#define CT_SIMPLE 1
#define CT_BYREFONLY 2
#define CT_VIRTUALBASE 4

typedef struct { const PVOID *VFTable; PVOID Spare; char Name[1]; } TYPEDESC;
typedef struct { int MDisp, PDisp, VDisp; } PMD;
/* everything is an RVA from the throwing (or catching) image */
typedef struct { DWORD Properties; int Type; PMD This; int Size; int Copy; } CATCHABLE64;
typedef struct { int Count; int Types[1]; } CATCHABLES64;
typedef struct { DWORD Attributes; int Unwind; int ForwardCompat; int Catchables; } THROWINFO64;
typedef struct { int ToState; int Action; } UNWINDENTRY64;
typedef struct { DWORD Adjectives; int Type; int DispCatchObj; int Handler; DWORD DispFrame; } HANDLERTYPE64;
typedef struct { int TryLow, TryHigh, CatchHigh, NumCatches; int Handlers; } TRYBLOCK64;
typedef struct { int Ip; int State; } IPSTATE64;
typedef struct { DWORD Magic; int MaxState; int Unwind; DWORD NumTry; int Try; DWORD NumIp; int IpMap; int UnwindHelp; int ESTypes; DWORD EHFlags; } FUNCINFO64;

/* one catch handler, whichever table format it came from */
typedef struct { DWORD Adjectives; TYPEDESC *Type; int DispCatchObj; PVOID Handler; ULONG_PTR DispFrame; } CATCH;
typedef struct { int TryLow, TryHigh, CatchHigh; ULONG NumCatches; CATCH Catches[16]; } TRY;
typedef struct { int ToState; PVOID Action; int Type; int ObjOffset; } UNWIND;

static PVOID Adjust(PVOID Obj, const PMD *m)
{
    PUCHAR p = (PUCHAR)Obj + m->MDisp;
    if (m->PDisp >= 0) {
        PUCHAR vbt = *(PUCHAR *)((PUCHAR)Obj + m->PDisp);
        p += *(int *)(vbt + m->VDisp) + m->PDisp;
    }
    return p;
}

static const CATCHABLE64 *FindCatchable(const CATCH *h, const THROWINFO64 *ti, ULONG_PTR tb)
{
    const CATCHABLES64 *cs = (const CATCHABLES64 *)(tb + ti->Catchables);
    for (int i = 0; i < cs->Count; i++) {
        const CATCHABLE64 *ct = (const CATCHABLE64 *)(tb + cs->Types[i]);
        const TYPEDESC *td = (const TYPEDESC *)(tb + ct->Type);
        if (!h->Type || !h->Type->Name[0]) return ct;
        if (h->Type != td && strcmp(h->Type->Name, td->Name)) continue;
        if ((ct->Properties & CT_BYREFONLY) && !(h->Adjectives & HT_REFERENCE)) continue;
        if ((ti->Attributes & 1) && !(h->Adjectives & HT_CONST)) continue;
        if ((ti->Attributes & 2) && !(h->Adjectives & HT_VOLATILE)) continue;
        return ct;
    }
    return NULL;
}

static VOID BuildCatchObject(ULONG_PTR Frame, const CATCH *h, const CATCHABLE64 *ct, ULONG_PTR tb, PVOID Obj)
{
    if (!h->Type || !h->Type->Name[0] || !h->DispCatchObj || !ct) return;
    PUCHAR dst = (PUCHAR)Frame + h->DispCatchObj;
    if (h->Adjectives & HT_REFERENCE) { *(PVOID *)dst = Adjust(Obj, &ct->This); return; }
    if (ct->Properties & CT_SIMPLE) {
        memcpy(dst, Obj, ct->Size);
        if (ct->Size == sizeof(PVOID) && *(PVOID *)dst) *(PVOID *)dst = Adjust(*(PVOID *)dst, &ct->This);
        return;
    }
    PVOID src = Adjust(Obj, &ct->This);
    if (!ct->Copy) memcpy(dst, src, ct->Size);
    else W64CallThis2((PVOID)(tb + ct->Copy), dst, src, (ct->Properties & CT_VIRTUALBASE) ? 1 : 0);
}

static VOID DestroyObject(PVOID Obj, const THROWINFO64 *ti, ULONG_PTR tb)
{
    if (Obj && ti && ti->Unwind) W64CallThis((PVOID)(tb + ti->Unwind), Obj);
}

/* the function's tables, read into one shape */
typedef struct {
    ULONG_PTR Base;
    int State;                          /* where the pc is */
    ULONG NumTry;
    TRY *Try;
    ULONG NumUnwind;
    UNWIND *Unwind;
    BOOLEAN InCatch;                    /* the pc is in a catch funclet */
    ULONG_PTR DispFrame;                /* catch funclets: where the parent's frame pointer is */
    int UnwindHelp;                     /* FH3: the frame's state slot, or 0 */
} EHINFO;

static int IpToState3(const FUNCINFO64 *fi, ULONG_PTR Base, ULONG_PTR Pc)
{
    const IPSTATE64 *m = (const IPSTATE64 *)(Base + fi->IpMap);
    DWORD rva = (DWORD)(Pc - Base);
    int state = -1;
    for (DWORD i = 0; i < fi->NumIp; i++) {
        if ((DWORD)m[i].Ip > rva) break;
        state = m[i].State;
    }
    return state;
}

static BOOLEAN ReadFh3(EHINFO *e, const FUNCINFO64 *fi, ULONG_PTR Base, ULONG_PTR Pc, ULONG_PTR Frame)
{
    if ((fi->Magic & 0x1FFFFFFF) < CXX_MAGIC_LO || (fi->Magic & 0x1FFFFFFF) > CXX_MAGIC_HI) return FALSE;
    e->Base = Base;
    e->State = IpToState3(fi, Base, Pc);
    UNREFERENCED_PARAMETER(Frame);
    e->NumUnwind = fi->MaxState;
    e->Unwind = ExAllocatePoolZero(NonPagedPool, sizeof(UNWIND) * (fi->MaxState + 1), 'eC64');
    e->NumTry = fi->NumTry;
    e->Try = ExAllocatePoolZero(NonPagedPool, sizeof(TRY) * (fi->NumTry + 1), 'eC64');
    if (!e->Unwind || !e->Try) return FALSE;
    const UNWINDENTRY64 *u = (const UNWINDENTRY64 *)(Base + fi->Unwind);
    for (int i = 0; i < fi->MaxState; i++) { e->Unwind[i].ToState = u[i].ToState; e->Unwind[i].Action = u[i].Action ? (PVOID)(Base + u[i].Action) : NULL; }
    const TRYBLOCK64 *t = (const TRYBLOCK64 *)(Base + fi->Try);
    for (DWORD i = 0; i < fi->NumTry; i++) {
        TRY *d = &e->Try[i];
        d->TryLow = t[i].TryLow; d->TryHigh = t[i].TryHigh; d->CatchHigh = t[i].CatchHigh;
        d->NumCatches = MIN((ULONG)t[i].NumCatches, 16u);
        const HANDLERTYPE64 *h = (const HANDLERTYPE64 *)(Base + t[i].Handlers);
        for (ULONG k = 0; k < d->NumCatches; k++) {
            d->Catches[k].Adjectives = h[k].Adjectives;
            d->Catches[k].Type = h[k].Type ? (TYPEDESC *)(Base + h[k].Type) : NULL;
            d->Catches[k].DispCatchObj = h[k].DispCatchObj;
            d->Catches[k].Handler = (PVOID)(Base + h[k].Handler);
            d->Catches[k].DispFrame = h[k].DispFrame;
        }
        if (e->State > d->TryHigh && e->State <= d->CatchHigh && d->NumCatches) { e->InCatch = TRUE; e->DispFrame = d->Catches[0].DispFrame; }
    }
    return TRUE;
}

/* FH4: the compressed tables of Visual C++ 2019 and later (vcruntime140_1.dll) */
static ULONG ReadUnsigned(PUCHAR *p)
{
    static const signed char negLen[16] = { -1, -2, -1, -3, -1, -2, -1, -4, -1, -2, -1, -3, -1, -2, -1, -5 };
    static const UCHAR shift[16] = { 25, 18, 25, 11, 25, 18, 25, 4, 25, 18, 25, 11, 25, 18, 25, 0 };
    ULONG bits = **p & 0x0F;
    int nl = negLen[bits];
    ULONG v = *(ULONG *)(*p - nl - 4);
    v >>= shift[bits];
    *p -= nl;
    return v;
}
static LONG ReadInt(PUCHAR *p) { LONG v = *(LONG *)*p; *p += 4; return v; }

static BOOLEAN ReadFh4(EHINFO *e, PUCHAR fi, ULONG_PTR Base, ULONG_PTR Pc, ULONG_PTR FuncStart)
{
    e->Base = Base;
    UCHAR hdr = *fi++;
    BOOLEAN isCatch = hdr & 1, isSeparated = (hdr >> 1) & 1, bbt = (hdr >> 2) & 1, hasUnwind = (hdr >> 3) & 1, hasTry = (hdr >> 4) & 1;
    if (bbt) ReadUnsigned(&fi);
    LONG unwindRva = hasUnwind ? ReadInt(&fi) : 0;
    LONG tryRva = hasTry ? ReadInt(&fi) : 0;
    LONG ipRva = ReadInt(&fi);
    e->DispFrame = isCatch ? ReadUnsigned(&fi) : 0;
    e->InCatch = isCatch;

    /* the unwind map: entries link to the state they lead to by a byte offset back */
    ULONG offsets[512];
    e->NumUnwind = 0;
    if (unwindRva) {
        PUCHAR p = (PUCHAR)(Base + unwindRva);
        ULONG n = MIN(ReadUnsigned(&p), 512u);
        e->Unwind = ExAllocatePoolZero(NonPagedPool, sizeof(UNWIND) * (n + 1), 'eC64');
        if (!e->Unwind) return FALSE;
        PUCHAR start = p;
        ULONG nextOff[512];
        for (ULONG i = 0; i < n; i++) {
            offsets[i] = (ULONG)(p - start);
            ULONG v = ReadUnsigned(&p);
            int type = v & 3;
            nextOff[i] = v >> 2;
            e->Unwind[i].Type = type;
            if (type == 1 || type == 2) { e->Unwind[i].Action = (PVOID)(Base + ReadInt(&p)); e->Unwind[i].ObjOffset = (int)ReadUnsigned(&p); }
            else if (type == 3) e->Unwind[i].Action = (PVOID)(Base + ReadInt(&p));
        }
        for (ULONG i = 0; i < n; i++) {
            /* the next state: the entry that starts nextOffset bytes before this one */
            e->Unwind[i].ToState = -1;
            if (!nextOff[i]) continue;
            ULONG target = offsets[i] - nextOff[i];
            for (ULONG k = 0; k < i; k++) if (offsets[k] == target) { e->Unwind[i].ToState = (int)k; break; }
        }
        e->NumUnwind = n;
    }
    /* the try blocks */
    e->NumTry = 0;
    if (tryRva) {
        PUCHAR p = (PUCHAR)(Base + tryRva);
        ULONG n = MIN(ReadUnsigned(&p), 64u);
        e->Try = ExAllocatePoolZero(NonPagedPool, sizeof(TRY) * (n + 1), 'eC64');
        if (!e->Try) return FALSE;
        for (ULONG i = 0; i < n; i++) {
            TRY *d = &e->Try[i];
            d->TryLow = (int)ReadUnsigned(&p);
            d->TryHigh = (int)ReadUnsigned(&p);
            d->CatchHigh = (int)ReadUnsigned(&p);
            PUCHAR h = (PUCHAR)(Base + ReadInt(&p));
            ULONG nc = MIN(ReadUnsigned(&h), 16u);
            d->NumCatches = nc;
            for (ULONG k = 0; k < nc; k++) {
                UCHAR f = *h++;
                CATCH *c = &d->Catches[k];
                if (f & 0x01) c->Adjectives = ReadUnsigned(&h);
                if (f & 0x02) { LONG t = ReadInt(&h); c->Type = t ? (TYPEDESC *)(Base + t) : NULL; }
                if (f & 0x04) c->DispCatchObj = (int)ReadUnsigned(&h);
                c->Handler = (PVOID)(Base + ReadInt(&h));
                ULONG conts = (f >> 4) & 3;
                for (ULONG j = 0; j < conts; j++) { if (f & 0x08) ReadInt(&h); else ReadUnsigned(&h); }
            }
        }
        e->NumTry = n;
    }
    if (!e->Try) e->Try = ExAllocatePoolZero(NonPagedPool, sizeof(TRY), 'eC64');
    /* where the pc is: the ip-to-state map (one per funclet when separated) */
    e->State = -1;
    PUCHAR m = (PUCHAR)(Base + ipRva);
    if (isSeparated) {
        ULONG n = ReadUnsigned(&m);
        PUCHAR found = NULL;
        for (ULONG i = 0; i < n; i++) {
            LONG fs = ReadInt(&m), map = ReadInt(&m);
            if ((ULONG_PTR)(Base + fs) == FuncStart) found = (PUCHAR)(Base + map);
        }
        m = found;
    }
    if (m) {
        ULONG n = ReadUnsigned(&m);
        ULONG_PTR ip = FuncStart;
        for (ULONG i = 0; i < n; i++) {
            ip += ReadUnsigned(&m);
            int s = (int)ReadUnsigned(&m) - 1;
            if (ip > Pc) break;
            e->State = s;
        }
    }
    /* FH4 numbers states by unwind map entry; the try blocks use the same numbers */
    return TRUE;
}

static VOID FreeInfo(EHINFO *e)
{
    if (e->Unwind) ExFreePool(e->Unwind);
    if (e->Try) ExFreePool(e->Try);
}

/* run the destructors from the current state down to Target */
static VOID UnwindTo(EHINFO *e, ULONG_PTR Frame, int Target, int Floor)
{
    int cur = e->State, guard = 0;
    while (cur != Target && cur > Floor && cur >= 0 && (ULONG)cur < e->NumUnwind && guard++ < 10000) {
        UNWIND *u = &e->Unwind[cur];
        int next = u->ToState;
        if (u->Action) {
            if (u->Type == 1) W64CallThis(u->Action, (PVOID)(Frame + u->ObjOffset));
            else if (u->Type == 2) W64CallThis(u->Action, *(PVOID *)(Frame + u->ObjOffset));
            else W64CallFunclet(u->Action, Frame);
        }
        cur = next;
    }
    e->State = cur;
}

/* what a catch needs once the stack is unwound to its frame (the consolidation callback's record) */
typedef struct {
    PVOID Funclet;
    ULONG_PTR Frame;                /* the parent function's establisher frame */
    PVOID Obj;
    const THROWINFO64 *Ti;
    ULONG_PTR TiBase;
    EHINFO Info;
    int TryLow, TryHigh;
} CATCH_RUN;

/* STATUS_UNWIND_CONSOLIDATE callback: everything above the catching frame is gone; run the catch */
static PVOID WINAPI RunCatch(PEXCEPTION_RECORD Rec)
{
    CATCH_RUN *r = (CATCH_RUN *)Rec->ExceptionInformation[1];
    CXX_STATE *cs = CxxState();
    PVOID prevObj = cs ? cs->Obj : NULL, prevTi = cs ? cs->Ti : NULL;
    ULONG_PTR prevBase = cs ? cs->TiBase : 0;
    ULONG slot = cs ? cs->N : 0;
    if (cs) {
        cs->Obj = r->Obj; cs->Ti = (PVOID)r->Ti; cs->TiBase = r->TiBase;
        if (slot < MAX_CATCH) {
            ULONG_PTR sp;
            __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
            cs->C[slot].FuncletFrame = sp;
            cs->C[slot].Parent = *(PCONTEXT)Rec->ExceptionInformation[3];
            cs->C[slot].ParentFrame = r->Frame;
            cs->C[slot].ParentState = r->TryLow;
            cs->N = slot + 1;
        }
    }
    PW32_THREAD t = W32CurrentThread();
    if (t) t->CxxUncaught = t->CxxUncaught > 0 ? t->CxxUncaught - 1 : 0;
    PVOID cont = (PVOID)W64CallFunclet(r->Funclet, r->Frame);
    if (cs) { cs->N = slot; cs->Obj = prevObj; cs->Ti = prevTi; cs->TiBase = prevBase; }
    if (r->Ti) DestroyObject(r->Obj, r->Ti, r->TiBase);
    FreeInfo(&r->Info);
    ExFreePool(r);
    return cont;
}

/* the frame handler for both formats */
static DWORD CxxFrameHandler(PEXCEPTION_RECORD Rec, ULONG_PTR Frame, PCONTEXT Ctx, PDISPATCHER_CONTEXT Dc, BOOLEAN Fh4)
{
    UNREFERENCED_PARAMETER(Ctx);
    EHINFO e;
    memset(&e, 0, sizeof(e));
    ULONG_PTR funcStart = Dc->ImageBase + Dc->FunctionEntry->BeginAddress;
    PVOID fi = (PVOID)(Dc->ImageBase + *(PULONG)Dc->HandlerData);
    ULONG_PTR frame = Frame;
    BOOLEAN ok = Fh4 ? ReadFh4(&e, fi, Dc->ImageBase, Dc->ControlPc, funcStart)
                     : ReadFh3(&e, fi, Dc->ImageBase, Dc->ControlPc, Frame);
    if (!ok) { FreeInfo(&e); return ExceptionContinueSearch; }
    /* code in a catch funclet works on its parent's frame */
    if (e.InCatch && e.DispFrame) frame = *(PULONG_PTR)(Frame + e.DispFrame);
    /* the parent of a catch that is running: the try's objects are already gone */
    CXX_STATE *ovr = CxxState();
    if (ovr && ovr->OverrideFrame && ovr->OverrideFrame == Frame && !e.InCatch) { e.State = ovr->OverrideState; ovr->OverrideFrame = 0; }

    if (Rec->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) {
        int target = -1;
        if ((Rec->ExceptionFlags & EXCEPTION_TARGET_UNWIND) && Rec->ExceptionCode == STATUS_UNWIND_CONSOLIDATE && Rec->NumberParameters >= 2) {
            CATCH_RUN *r = (CATCH_RUN *)Rec->ExceptionInformation[1];
            target = r->TryLow;
        }
        /* a catch funclet unwinds only the catch block's own objects; the function's are its frame's */
        int floor = -2;
        if (e.InCatch)
            for (ULONG b = 0; b < e.NumTry; b++)
                if (e.State > e.Try[b].TryHigh && e.State <= e.Try[b].CatchHigh) { floor = e.Try[b].TryHigh; break; }
        if (e.NumUnwind) UnwindTo(&e, frame, target, floor);
        FreeInfo(&e);
        return ExceptionContinueSearch;
    }

    BOOLEAN cxx = Rec->ExceptionCode == EXCEPTION_MSVC_CPP && Rec->NumberParameters >= 3 &&
                  (Rec->ExceptionInformation[0] & 0x1FFFFFFF) >= CXX_MAGIC_LO;
    PVOID obj = cxx ? (PVOID)Rec->ExceptionInformation[1] : NULL;
    const THROWINFO64 *ti = cxx ? (const THROWINFO64 *)Rec->ExceptionInformation[2] : NULL;
    ULONG_PTR tb = cxx && Rec->NumberParameters >= 4 ? Rec->ExceptionInformation[3] : 0;
    if (cxx && !ti) {
        /* throw; inside a catch: the exception being handled */
        CXX_STATE *cs = CxxState();
        if (!cs || !cs->Ti) { FreeInfo(&e); return ExceptionContinueSearch; }
        obj = cs->Obj; ti = cs->Ti; tb = cs->TiBase;
        Rec->ExceptionInformation[1] = (ULONG_PTR)obj;
        Rec->ExceptionInformation[2] = (ULONG_PTR)ti;
        if (Rec->NumberParameters < 4) Rec->NumberParameters = 4;
        Rec->ExceptionInformation[3] = tb;
    }
    if (!cxx) {
        /* a system exception: an SE translator turns it into a C++ one; otherwise only catch (...) takes it,
           and only with /EHa (which we can't tell): Visual C++ programs built with /EHsc never expect it */
        FreeInfo(&e);
        return ExceptionContinueSearch;
    }
    for (ULONG b = 0; b < e.NumTry; b++) {
        TRY *tr = &e.Try[b];
        if (e.State < tr->TryLow || e.State > tr->TryHigh) continue;
        for (ULONG k = 0; k < tr->NumCatches; k++) {
            CATCH *h = &tr->Catches[k];
            const CATCHABLE64 *ct = FindCatchable(h, ti, tb);
            if (!ct) continue;
            /* this one */
            BuildCatchObject(frame, h, (h->Type && h->Type->Name[0]) ? ct : NULL, tb, obj);
            CATCH_RUN *r = ExAllocatePoolZero(NonPagedPool, sizeof(CATCH_RUN), 'rC64');
            if (!r) { FreeInfo(&e); return ExceptionContinueSearch; }
            r->Funclet = h->Handler;
            r->Frame = frame;
            r->Obj = obj;
            r->Ti = ti;
            r->TiBase = tb;
            r->Info = e;
            r->TryLow = tr->TryLow;
            r->TryHigh = tr->TryHigh;
            EXCEPTION_RECORD cr;
            memset(&cr, 0, sizeof(cr));
            cr.ExceptionCode = STATUS_UNWIND_CONSOLIDATE;
            cr.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
            cr.NumberParameters = 3;
            cr.ExceptionInformation[0] = (ULONG_PTR)RunCatch;
            cr.ExceptionInformation[1] = (ULONG_PTR)r;
            cr.ExceptionInformation[2] = Frame;
            /* unwind to the function that has the try (a catch funclet's parent, if this is one) */
            ntdll_RtlUnwindEx(e.InCatch ? frame : Frame, Dc->ControlPc, &cr, 0, Dc->ContextRecord, NULL);
        }
    }
    FreeInfo(&e);
    return ExceptionContinueSearch;
}

DWORD WINAPI msvcrt___CxxFrameHandler3(PEXCEPTION_RECORD Rec, ULONG_PTR Frame, PCONTEXT Ctx, PDISPATCHER_CONTEXT Dc)
{
    return CxxFrameHandler(Rec, Frame, Ctx, Dc, FALSE);
}
DWORD WINAPI msvcrt___CxxFrameHandler(PEXCEPTION_RECORD Rec, ULONG_PTR Frame, PCONTEXT Ctx, PDISPATCHER_CONTEXT Dc)
{
    return CxxFrameHandler(Rec, Frame, Ctx, Dc, FALSE);
}
DWORD WINAPI msvcrt___CxxFrameHandler2(PEXCEPTION_RECORD Rec, ULONG_PTR Frame, PCONTEXT Ctx, PDISPATCHER_CONTEXT Dc)
{
    return CxxFrameHandler(Rec, Frame, Ctx, Dc, FALSE);
}
DWORD WINAPI msvcrt___CxxFrameHandler4(PEXCEPTION_RECORD Rec, ULONG_PTR Frame, PCONTEXT Ctx, PDISPATCHER_CONTEXT Dc)
{
    return CxxFrameHandler(Rec, Frame, Ctx, Dc, TRUE);
}

/* throw: the asm entry (msvcrt__CxxThrowException) captures the thrower's context */
VOID W64CxxThrow(PVOID Obj, PVOID Ti, PCONTEXT Ctx)
{
    ULONG_PTR base = 0;
    PW32_MODULE m = ModuleOf(W32CurrentProcess(), (ULONG_PTR)Ti);
    if (m) base = (ULONG_PTR)m->Base;
    ULONG_PTR args[4] = { CXX_MAGIC_LO, (ULONG_PTR)Obj, (ULONG_PTR)Ti, base };
    PW32_THREAD t = W32CurrentThread();
    if (t) t->CxxUncaught++;
    W64RaiseException(EXCEPTION_MSVC_CPP, EXCEPTION_NONCONTINUABLE, 4, args, Ctx);
}

/* ------------------------------------------------------------ the CRT's x64 odds and ends */
/* setjmp/longjmp: msvcrt's x64 jmp_buf (Frame, Rbx, Rsp, Rbp, Rsi, Rdi, R12-R15, Rip, MxCsr/FpCsr, Xmm6-15) */
/* (they are in amd64/msvcrt.asm) */

#endif
