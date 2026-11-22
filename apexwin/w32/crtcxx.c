/*
 * crtcxx.c - msvcrt: C++. Exceptions as Visual C++ makes them (throw is
 * _CxxThrowException; each function's FuncInfo tables drive __CxxFrameHandler, which finds
 * a catch, unwinds, runs the catch block and continues after it), type_info and RTTI casts,
 * the std::exception class, and terminate/unexpected.
 *
 * Member functions use the thiscall convention (this in ECX).
 */
#include "crt.h"

#ifdef __x86_64__
#define THISCALL __attribute__((ms_abi))      /* x64: "this" is just the first argument */
#else
#define THISCALL __attribute__((thiscall))
#endif
#define CXX_MAGIC_LO 0x19930520
#define CXX_MAGIC_HI 0x19930522

/* ------------------------------------------------------------ the compiler's tables */
typedef struct { const PVOID *VFTable; PVOID Spare; char Name[1]; } TYPEDESC;
typedef struct { int MDisp, PDisp, VDisp; } PMD;
typedef struct { DWORD Properties; TYPEDESC *Type; PMD This; int Size; PVOID Copy; } CATCHABLE;
typedef struct { int Count; CATCHABLE *Types[1]; } CATCHABLES;
typedef struct { DWORD Attributes; PVOID Unwind; PVOID ForwardCompat; CATCHABLES *Catchables; } THROWINFO;
typedef struct { int ToState; PVOID Action; } UNWINDENTRY;
typedef struct { DWORD Adjectives; TYPEDESC *Type; int DispCatchObj; PVOID Handler; } HANDLERTYPE;
typedef struct { int TryLow, TryHigh, CatchHigh, NumCatches; HANDLERTYPE *Handlers; } TRYBLOCK;
typedef struct { DWORD Magic; int MaxState; UNWINDENTRY *Unwind; DWORD NumTry; TRYBLOCK *Try; DWORD NumIp; PVOID IpMap; PVOID ESTypes; DWORD EHFlags; } FUNCINFO;
/* the frame of a function with C++ exception handling: the registration at ebp - 0x0C */
typedef struct { PVOID Next; PVOID Handler; int State; } CXXFRAME;

#define HT_CONST 1
#define HT_VOLATILE 2
#define HT_UNALIGNED 4
#define HT_REFERENCE 8
#define CT_SIMPLE 1
#define CT_BYREFONLY 2
#define CT_VIRTUALBASE 4

/* asm helpers (msvcrt.asm) */
PVOID __cdecl CxxCallWithEbp(PVOID Fn, ULONG Ebp);
VOID __cdecl CxxJump(PVOID Target, ULONG Ebp, ULONG Esp) __attribute__((noreturn));
VOID __cdecl CxxCallThis(PVOID Fn, PVOID This);
VOID __cdecl CxxCallThis1(PVOID Fn, PVOID This, PVOID Arg);
VOID __cdecl CxxCallThis2(PVOID Fn, PVOID This, PVOID Arg, int Arg2);

VOID WINAPI ntdll_RtlUnwind(PEXCEPTION_REGISTRATION TargetFrame, PVOID TargetIp, PEXCEPTION_RECORD Rec, PVOID ReturnValue);
static ULONG EbpOf(CXXFRAME *f) { return (ULONG)f + 0x0C; }

/* ------------------------------------------------------------ unwinding a frame */
static VOID UnwindToState(CXXFRAME *f, const FUNCINFO *fi, int Target)
{
    int cur = f->State;
    int guard = 0;
    while (cur != Target && cur >= 0 && cur < fi->MaxState && guard++ < 10000) {
        UNWINDENTRY *e = &fi->Unwind[cur];
        int next = e->ToState;
        f->State = next;            /* first, so a destructor that throws doesn't run twice */
        if (e->Action) CxxCallWithEbp(e->Action, EbpOf(f));
        cur = next;
    }
    f->State = cur;
}

/* a pointer to the thrown object, as the type caught sees it */
static PVOID Adjust(PVOID Obj, const PMD *m)
{
    PUCHAR p = (PUCHAR)Obj + m->MDisp;
    if (m->PDisp >= 0) {
        PUCHAR vbt = *(PUCHAR *)((PUCHAR)Obj + m->PDisp);
        p += *(int *)(vbt + m->VDisp) + m->PDisp;
    }
    return p;
}

static BOOLEAN TypeMatch(const HANDLERTYPE *h, const CATCHABLE *ct, const THROWINFO *ti)
{
    if (!h->Type || !h->Type->Name[0]) return TRUE;            /* catch (...) */
    if (h->Type != ct->Type && strcmp(h->Type->Name, ct->Type->Name)) return FALSE;
    /* a reference-only type (a thrown pointer's base, for example) needs a reference */
    if ((ct->Properties & CT_BYREFONLY) && !(h->Adjectives & HT_REFERENCE)) return FALSE;
    /* const and volatile on what's thrown must be allowed by what's caught */
    if ((ti->Attributes & 1) && !(h->Adjectives & HT_CONST)) return FALSE;
    if ((ti->Attributes & 2) && !(h->Adjectives & HT_VOLATILE)) return FALSE;
    return TRUE;
}

/* the catch block's object: a reference, a plain copy or a copy constructor */
static VOID BuildCatchObject(CXXFRAME *f, const HANDLERTYPE *h, const CATCHABLE *ct, PVOID Obj)
{
    if (!h->Type || !h->Type->Name[0] || !h->DispCatchObj) return;
    PUCHAR dst = (PUCHAR)EbpOf(f) + h->DispCatchObj;
    if (h->Adjectives & HT_REFERENCE) { *(PVOID *)dst = Adjust(Obj, &ct->This); return; }
    if (ct->Properties & CT_SIMPLE) {
        memcpy(dst, Obj, ct->Size);
        /* a pointer caught as a base class pointer */
        if (ct->Size == sizeof(PVOID) && *(PVOID *)dst) *(PVOID *)dst = Adjust(*(PVOID *)dst, &ct->This);
        return;
    }
    PVOID src = Adjust(Obj, &ct->This);
    if (!ct->Copy) memcpy(dst, src, ct->Size);
    else if (ct->Properties & CT_VIRTUALBASE) CxxCallThis2(ct->Copy, dst, src, 1);
    else CxxCallThis1(ct->Copy, dst, src);
}

static VOID DestroyObject(PVOID Obj, const THROWINFO *ti)
{
    if (Obj && ti && ti->Unwind) CxxCallThis(ti->Unwind, Obj);
}

/* the frame handler; eax had the FuncInfo (see msvcrt.asm) */
#ifndef __x86_64__
DWORD __cdecl CxxFrameHandler(PEXCEPTION_RECORD Rec, CXXFRAME *Frame, PCONTEXT Ctx, PVOID Dc, const FUNCINFO *Fi)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Dc);
    if (!Fi || (Fi->Magic & 0x1FFFFFFF) < CXX_MAGIC_LO || (Fi->Magic & 0x1FFFFFFF) > CXX_MAGIC_HI) return 1;
    if (Rec->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) {
        if (Fi->MaxState > 0) UnwindToState(Frame, Fi, -1);
        return 1;                                   /* ExceptionContinueSearch */
    }
    if (!Fi->NumTry) return 1;
    PW32_THREAD t = W32CurrentThread();
    BOOLEAN cxx = Rec->ExceptionCode == EXCEPTION_MSVC_CPP && Rec->NumberParameters >= 3;
    PVOID obj = cxx ? (PVOID)Rec->ExceptionInformation[1] : NULL;
    const THROWINFO *ti = cxx ? (const THROWINFO *)Rec->ExceptionInformation[2] : NULL;
    if (cxx && !ti && t) {
        /* throw; inside a catch: the exception being handled */
        obj = t->CxxObject;
        ti = t->CxxThrowInfo;
        if (!ti) return 1;
        Rec->ExceptionInformation[1] = (ULONG_PTR)obj;
        Rec->ExceptionInformation[2] = (ULONG_PTR)ti;
    }
    int state = Frame->State;
    for (DWORD b = 0; b < Fi->NumTry; b++) {
        const TRYBLOCK *tb = &Fi->Try[b];
        if (state < tb->TryLow || state > tb->TryHigh) continue;
        for (int k = 0; k < tb->NumCatches; k++) {
            const HANDLERTYPE *h = &tb->Handlers[k];
            const CATCHABLE *match = NULL;
            if (cxx) {
                for (int c = 0; c < ti->Catchables->Count && !match; c++)
                    if (TypeMatch(h, ti->Catchables->Types[c], ti)) match = ti->Catchables->Types[c];
                if (!match) continue;
            } else if (h->Type && h->Type->Name[0]) continue;   /* only catch (...) takes a system exception */
            /* this one: everything above goes, then this frame down to the try */
            ntdll_RtlUnwind((PEXCEPTION_REGISTRATION)Frame, NULL, Rec, NULL);
            if (cxx) BuildCatchObject(Frame, h, match, obj);
            UnwindToState(Frame, Fi, tb->TryLow);
            Frame->State = tb->TryHigh + 1;
            PVOID prevObj = t ? t->CxxObject : NULL, prevTi = t ? t->CxxThrowInfo : NULL;
            if (t) { t->CxxObject = obj; t->CxxThrowInfo = (PVOID)ti; t->CxxUncaught = 0; }
            /* the catch funclet stores its own esp in the frame's saved-esp slot: the parent's comes back after */
            ULONG *espSlot = (ULONG *)(EbpOf(Frame) - 0x10);
            ULONG parentEsp = *espSlot;
            ULONG slot = 0;
            if (t) {
                /* catch blocks this exception leaves behind: deeper frames, or a catch of this same frame
                   (a throw from inside it); the oldest one of this frame still has the parent's esp */
                ULONG d = t->CxxCatchDepth;
                for (ULONG i = 0; i < d; i++)
                    if ((ULONG)t->CxxCatchFrame[i] <= (ULONG)Frame) {
                        if (t->CxxCatchFrame[i] == Frame) parentEsp = t->CxxCatchEsp[i];
                        d = i;
                        break;
                    }
                t->CxxCatchDepth = d;
                slot = d;
                if (slot < 16) { t->CxxCatchFrame[slot] = Frame; t->CxxCatchEsp[slot] = parentEsp; t->CxxCatchDepth = slot + 1; }
            }
            PVOID cont = CxxCallWithEbp(h->Handler, EbpOf(Frame));
            if (t && t->CxxCatchDepth > slot) t->CxxCatchDepth = slot;
            *espSlot = parentEsp;
            /* the catch block finished: the exception object goes */
            if (t) { t->CxxObject = prevObj; t->CxxThrowInfo = prevTi; }
            if (cxx) DestroyObject(obj, ti);
            CxxJump(cont, EbpOf(Frame), parentEsp);
        }
    }
    return 1;
}
#endif

/* throw (x86-64: amd64/w32entry.asm and w64seh.c) */
#ifndef __x86_64__
VOID WINAPI msvcrt__CxxThrowException(PVOID Obj, const THROWINFO *Ti)
{
    ULONG_PTR args[3] = { CXX_MAGIC_LO, (ULONG_PTR)Obj, (ULONG_PTR)Ti };
    PW32_THREAD t = W32CurrentThread();
    if (t) t->CxxUncaught++;
    W32RaiseException(EXCEPTION_MSVC_CPP, EXCEPTION_NONCONTINUABLE, 3, args);
}
#endif
int __cdecl msvcrt___uncaught_exception(VOID) { PW32_THREAD t = W32CurrentThread(); return t && t->CxxUncaught > 0; }
int __cdecl msvcrt___CxxExceptionFilter(PVOID ptrs, PVOID type, int flags, PVOID *copy) { UNREFERENCED_PARAMETER(ptrs); UNREFERENCED_PARAMETER(type); UNREFERENCED_PARAMETER(flags); UNREFERENCED_PARAMETER(copy); return 0; }
int __cdecl msvcrt___CxxDetectRethrow(PVOID ptrs) { UNREFERENCED_PARAMETER(ptrs); return 0; }
int __cdecl msvcrt___CxxQueryExceptionSize(VOID) { return 8; }
int __cdecl msvcrt___CxxRegisterExceptionObject(PVOID p, PVOID s) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(s); return 1; }
int __cdecl msvcrt___CxxUnregisterExceptionObject(PVOID s, int r) { UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(r); return 0; }
int __cdecl msvcrt___CppXcptFilter(unsigned CLONG code, PVOID ptrs) { UNREFERENCED_PARAMETER(code); UNREFERENCED_PARAMETER(ptrs); return 0; }
PVOID __cdecl msvcrt__set_se_translator(PVOID f) { CRT *c = Crt(); PVOID o = c->SeTranslator; c->SeTranslator = f; return o; }

/* terminate and unexpected */
static VOID DefaultTerminate(VOID) { msvcrt_abort(); }
void __cdecl msvcrt_terminate(VOID)
{
    CRT *c = Crt();
    if (c->Terminate) ((void (__cdecl *)(void))c->Terminate)();
    DefaultTerminate();
}
void __cdecl msvcrt_unexpected(VOID)
{
    CRT *c = Crt();
    if (c->Unexpected) ((void (__cdecl *)(void))c->Unexpected)();
    msvcrt_terminate();
}
PVOID __cdecl msvcrt_set_terminate(PVOID f) { CRT *c = Crt(); PVOID o = c->Terminate; c->Terminate = f; return o; }
PVOID __cdecl msvcrt_set_unexpected(PVOID f) { CRT *c = Crt(); PVOID o = c->Unexpected; c->Unexpected = f; return o; }
PVOID __cdecl msvcrt__get_terminate(VOID) { return Crt()->Terminate; }
PVOID __cdecl msvcrt__get_unexpected(VOID) { return Crt()->Unexpected; }

/* ------------------------------------------------------------ type_info */
typedef struct { const PVOID *Vtbl; char *Undecorated; char Name[1]; } TYPEINFO;

/* ".?AVFoo@@" -> "class Foo"; enough of the scheme for the names RTTI gives */
static VOID Undecorate(const char *m, char *out, size_t n)
{
    out[0] = 0;
    if (m[0] == '.') m++;
    const char *kind = NULL;
    if (!strncmp(m, "?AV", 3)) kind = "class ";
    else if (!strncmp(m, "?AU", 3)) kind = "struct ";
    else if (!strncmp(m, "?AT", 3)) kind = "union ";
    else if (!strncmp(m, "?AW4", 4)) { kind = "enum "; m++; }
    if (kind) {
        m += 3;
        /* the name parts come innermost first: Foo@ns@@ -> ns::Foo */
        const char *parts[16];
        int lens[16], np = 0;
        while (*m && *m != '@' && np < 16) {
            const char *s = m;
            while (*m && *m != '@') m++;
            parts[np] = s;
            lens[np++] = (int)(m - s);
            if (*m == '@') m++;
        }
        strncpy(out, kind, n - 1);
        size_t k = strlen(out);
        for (int i = np - 1; i >= 0 && k + lens[i] + 3 < n; i--) {
            memcpy(out + k, parts[i], lens[i]);
            k += lens[i];
            if (i) { out[k++] = ':'; out[k++] = ':'; }
        }
        out[k] = 0;
        return;
    }
    static const struct { char c; const char *n; } basic[] = {
        { 'C', "signed char" }, { 'D', "char" }, { 'E', "unsigned char" }, { 'F', "short" }, { 'G', "unsigned short" },
        { 'H', "int" }, { 'I', "unsigned int" }, { 'J', "long" }, { 'K', "unsigned long" }, { 'M', "float" }, { 'N', "double" },
        { 'O', "long double" }, { 'X', "void" }, { '_', "bool" } };
    if (m[0] == 'P' && m[1] == 'A') {                 /* a pointer */
        Undecorate(m + 2, out, n - 2);
        strncat(out, " *", n - strlen(out) - 1);
        return;
    }
    for (ULONG i = 0; i < ARRAYSIZE(basic); i++) if (m[0] == basic[i].c) { strncpy(out, basic[i].n, n - 1); return; }
    if (!strncmp(m, "_J", 2)) { strncpy(out, "__int64", n - 1); return; }
    if (!strncmp(m, "_K", 2)) { strncpy(out, "unsigned __int64", n - 1); return; }
    strncpy(out, m, n - 1);
}

const char *THISCALL msvcrt_type_info_name(TYPEINFO *ti)
{
    if (!ti->Undecorated) {
        char buf[256];
        Undecorate(ti->Name, buf, sizeof(buf));
        char *s = msvcrt_malloc(strlen(buf) + 1);
        if (!s) return ti->Name;
        strcpy(s, buf);
        ti->Undecorated = s;
    }
    return ti->Undecorated;
}
const char *THISCALL msvcrt_type_info_raw_name(TYPEINFO *ti) { return ti->Name; }
int THISCALL msvcrt_type_info_eq(TYPEINFO *a, const TYPEINFO *b) { return !strcmp(a->Name, b->Name); }
int THISCALL msvcrt_type_info_ne(TYPEINFO *a, const TYPEINFO *b) { return strcmp(a->Name, b->Name) != 0; }
int THISCALL msvcrt_type_info_before(TYPEINFO *a, const TYPEINFO *b) { return strcmp(a->Name, b->Name) < 0; }
void THISCALL msvcrt_type_info_dtor(TYPEINFO *ti) { if (ti->Undecorated) { msvcrt_free(ti->Undecorated); ti->Undecorated = NULL; } }
static PVOID THISCALL TypeInfoDeletingDtor(TYPEINFO *ti, unsigned flags)
{
    msvcrt_type_info_dtor(ti);
    if (flags & 1) msvcrt_free(ti);
    return ti;
}
const PVOID msvcrt_type_info_vtable[2] = { (PVOID)TypeInfoDeletingDtor, NULL };

/* ------------------------------------------------------------ std::exception */
typedef struct { const PVOID *Vtbl; const char *What; int DoFree; } EXCEPTIONOBJ;
const PVOID msvcrt_exception_vtable[2];
static VOID SetWhat(EXCEPTIONOBJ *e, const char *w)
{
    if (w) {
        char *c = msvcrt_malloc(strlen(w) + 1);
        if (c) { strcpy(c, w); e->What = c; e->DoFree = 1; return; }
    }
    e->What = NULL;
    e->DoFree = 0;
}
EXCEPTIONOBJ *THISCALL msvcrt_exception_ctor(EXCEPTIONOBJ *e) { e->Vtbl = msvcrt_exception_vtable; e->What = NULL; e->DoFree = 0; return e; }
EXCEPTIONOBJ *THISCALL msvcrt_exception_ctor_str(EXCEPTIONOBJ *e, const char *const *w) { e->Vtbl = msvcrt_exception_vtable; SetWhat(e, w ? *w : NULL); return e; }
EXCEPTIONOBJ *THISCALL msvcrt_exception_copy(EXCEPTIONOBJ *e, const EXCEPTIONOBJ *o)
{
    e->Vtbl = msvcrt_exception_vtable;
    if (o->DoFree) SetWhat(e, o->What); else { e->What = o->What; e->DoFree = 0; }
    return e;
}
void THISCALL msvcrt_exception_dtor(EXCEPTIONOBJ *e) { if (e->DoFree && e->What) msvcrt_free((PVOID)e->What); e->What = NULL; e->DoFree = 0; }
EXCEPTIONOBJ *THISCALL msvcrt_exception_assign(EXCEPTIONOBJ *e, const EXCEPTIONOBJ *o)
{
    if (e != o) { msvcrt_exception_dtor(e); msvcrt_exception_copy(e, o); }
    return e;
}
const char *THISCALL msvcrt_exception_what(EXCEPTIONOBJ *e) { return e->What ? e->What : "Unknown exception"; }
static PVOID THISCALL ExceptionDeletingDtor(EXCEPTIONOBJ *e, unsigned flags)
{
    msvcrt_exception_dtor(e);
    if (flags & 1) msvcrt_free(e);
    return e;
}
const PVOID msvcrt_exception_vtable[2] = { (PVOID)ExceptionDeletingDtor, (PVOID)msvcrt_exception_what };

/* ------------------------------------------------------------ RTTI: typeid and dynamic_cast */
typedef struct { TYPEDESC *Type; DWORD NumContained; PMD Where; DWORD Attributes; } BASECLASSDESC;
typedef struct { DWORD Signature, Attributes, NumBases; BASECLASSDESC **Bases; } CLASSHIERARCHY;
typedef struct { DWORD Signature, Offset, CdOffset; TYPEDESC *Type; CLASSHIERARCHY *Hierarchy; } COMPLETEOBJECTLOCATOR;

static COMPLETEOBJECTLOCATOR *Locator(PVOID Obj) { return ((COMPLETEOBJECTLOCATOR **)(*(PVOID **)Obj))[-1]; }
static PVOID Complete(PVOID Obj) { COMPLETEOBJECTLOCATOR *l = Locator(Obj); return (PUCHAR)Obj - l->Offset; }

PVOID __cdecl msvcrt___RTtypeid(PVOID Obj)
{
    if (!Obj) { /* bad_typeid */ msvcrt_terminate(); return NULL; }
    return Locator(Obj)->Type;
}
PVOID __cdecl msvcrt___RTCastToVoid(PVOID Obj) { return Obj ? Complete(Obj) : NULL; }
PVOID __cdecl msvcrt___RTDynamicCast(PVOID Obj, LONG VfDelta, TYPEDESC *Src, TYPEDESC *Target, int IsRef)
{
    UNREFERENCED_PARAMETER(Src);
    if (!Obj) return NULL;
    PVOID full = (PUCHAR)Obj - VfDelta;
    COMPLETEOBJECTLOCATOR *l = Locator(full);
    PUCHAR base = (PUCHAR)full - l->Offset;
    CLASSHIERARCHY *h = l->Hierarchy;
    for (DWORD i = 0; i < h->NumBases; i++) {
        BASECLASSDESC *b = h->Bases[i];
        if (b->Type == Target || !strcmp(b->Type->Name, Target->Name)) return Adjust(base, &b->Where);
    }
    if (IsRef) msvcrt_terminate();          /* bad_cast */
    return NULL;
}
