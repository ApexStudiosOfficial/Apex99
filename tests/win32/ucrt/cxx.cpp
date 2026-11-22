// cxx.cpp - C++ exceptions with the Visual C++ ABI (_CxxThrowException, __CxxFrameHandler3)
struct Oops { int code; const char *why; };
struct Base { virtual ~Base() {} int v = 1; };
struct Derived : Base { int w = 2; };
static int destroyed;
struct Guard { ~Guard() { destroyed++; } };
static void thrower(int k)
{
    Guard g;
    if (k == 1) throw 5;
    if (k == 2) throw Oops{ 7, "seven" };
    if (k == 3) throw Derived();
}
extern "C" void __cdecl cxx_tests(void (*check)(const char *, int))
{
    int got = 0;
    try { thrower(1); } catch (int v) { got = v; }
    check("C++ throw int", got == 5 && destroyed == 1);
    try { thrower(2); } catch (const Oops &o) { got = o.code; }
    check("C++ throw struct by reference", got == 7 && destroyed == 2);
    try { thrower(3); } catch (Base &b) { got = b.v + 10; }
    check("C++ catch a derived class as its base", got == 11 && destroyed == 3);
    try { try { thrower(1); } catch (int) { throw; } } catch (...) { got = 99; }
    check("C++ rethrow, catch (...)", got == 99);
}
// the type_info vtable MSVC's type descriptors point at (the runtime compares names)
extern "C" const void *const type_info_vftable[2] = { 0, 0 };
#pragma comment(linker, "/alternatename:??_7type_info@@6B@=_type_info_vftable")
// operator new/delete are linked into the program in Visual C++ (they call malloc/free)
extern "C" __declspec(dllimport) void __cdecl free(void *);
void operator delete(void *p) noexcept { free(p); }
void operator delete(void *p, unsigned) noexcept { free(p); }
