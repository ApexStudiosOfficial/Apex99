/*
 * cxxrt.cpp - the C++ runtime the game needs, for the ApexOS kernel: new and
 * delete, static constructors, dynamic_cast (the Itanium C++ ABI's RTTI),
 * the out-of-line parts of libstdc++'s string and unordered_map, and the
 * "throw" helpers (the game is built without exceptions, so they stop it).
 */
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <new>

extern "C" {
	void* ScpAlloc(unsigned n);
	void ScpFree(void* p);
	void ScpFatal(const char* what);
	void ScpLog(const char* text);
}

/* ------------------------------------------------------------ memory */
void* operator new(std::size_t n) { void* p = ScpAlloc(n ? n : 1); if (!p) ScpFatal("out of memory"); return p; }
void* operator new[](std::size_t n) { return operator new(n); }
void operator delete(void* p) noexcept { if (p) ScpFree(p); }
void operator delete[](void* p) noexcept { if (p) ScpFree(p); }
void operator delete(void* p, std::size_t) noexcept { if (p) ScpFree(p); }
void operator delete[](void* p, std::size_t) noexcept { if (p) ScpFree(p); }
namespace std { new_handler set_new_handler(new_handler) noexcept { return nullptr; } }

/* ------------------------------------------------------------ static objects */
extern "C" {
	void* __dso_handle = nullptr;
	int __cxa_atexit(void (*)(void*), void*, void*) { return 0; }      /* the game's globals live forever */
	void __cxa_pure_virtual() { ScpFatal("pure virtual call"); }
	extern void (*__CTOR_LIST__[])(void);
}

/* run the constructors of the game's global objects once (the build renames .init_array to .ctors) */
extern "C" void ScpRunConstructors(void)
{
	static bool done;
	if (done) return;
	done = true;
	/* ld's PE script: -1, the entries, 0. The list itself may start unaligned (ld puts it right after
	   the text), but the .ctors entries are aligned. */
	/* the -1 and the entries are pointers: 4 bytes on x86, 8 on x86-64. (Milestone 33: this used to step
	   4 bytes on both, so on 64-bit ApexOS the first "constructor" was half the -1 - a stop error the
	   first time Pinball opened.) */
	constexpr uintptr_t P = sizeof(void*);
	auto at = reinterpret_cast<uintptr_t>(__CTOR_LIST__) + P;
	at = (at + P - 1) & ~(P - 1);
	for (auto p = reinterpret_cast<void (**)(void)>(at); *p; p++)
		(*p)();
}

/* ------------------------------------------------------------ errors */
[[noreturn]] static void Fail(const char* what) { ScpFatal(what); for (;;) {} }
namespace std {
	void __throw_bad_alloc() { Fail("bad_alloc"); }
	void __throw_bad_array_new_length() { Fail("bad_array_new_length"); }
	void __throw_length_error(const char* s) { Fail(s); }
	void __throw_logic_error(const char* s) { Fail(s); }
	void __throw_out_of_range(const char* s) { Fail(s); }
	void __throw_out_of_range_fmt(const char* s, ...) { Fail(s); }
	void __throw_invalid_argument(const char* s) { Fail(s); }
	void __throw_bad_function_call() { Fail("bad_function_call"); }
}

/* ------------------------------------------------------------ std::string and unordered_map */
template class std::__cxx11::basic_string<char>;

namespace std {
	size_t _Hash_bytes(const void* p, size_t n, size_t seed)
	{
		/* FNV-1a */
		size_t h = 2166136261u ^ seed;
		auto b = static_cast<const unsigned char*>(p);
		for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
		return h;
	}

	namespace __detail {
		static size_t NextPrime(size_t n)
		{
			if (n < 2) return 2;
			for (size_t c = n | 1;; c += 2) {
				bool prime = true;
				for (size_t d = 3; d * d <= c; d += 2) if (c % d == 0) { prime = false; break; }
				if (prime) return c;
			}
		}

		size_t _Prime_rehash_policy::_M_next_bkt(size_t n) const
		{
			size_t r = NextPrime(n);
			_M_next_resize = static_cast<size_t>(static_cast<float>(r) * _M_max_load_factor);
			return r;
		}

		std::pair<bool, size_t> _Prime_rehash_policy::_M_need_rehash(size_t buckets, size_t elements, size_t inserting) const
		{
			if (elements + inserting >= _M_next_resize) {
				float minBuckets = (static_cast<float>(elements) + static_cast<float>(inserting)) / _M_max_load_factor;
				if (minBuckets >= static_cast<float>(buckets)) {
					size_t want = static_cast<size_t>(minBuckets) + 1;
					if (want < buckets * 2) want = buckets * 2;
					return { true, _M_next_bkt(want) };
				}
				_M_next_resize = static_cast<size_t>(static_cast<float>(buckets) * _M_max_load_factor);
				return { false, 0 };
			}
			return { false, 0 };
		}
	}
}

/* ------------------------------------------------------------ RTTI and dynamic_cast */
/* The compiler emits type_info objects whose vtables are these classes'; only
   their layout and names matter here. */
namespace __cxxabiv1 {
	struct __class_type_info { virtual ~__class_type_info(); const char* __name; };
	struct __si_class_type_info : __class_type_info { const __class_type_info* __base; ~__si_class_type_info(); };
	struct __base_class_type_info { const __class_type_info* __base; long __offset_flags; };
	struct __vmi_class_type_info : __class_type_info {
		unsigned __flags, __base_count;
		__base_class_type_info BaseInfo[1];
		~__vmi_class_type_info();
	};
	__class_type_info::~__class_type_info() {}
	__si_class_type_info::~__si_class_type_info() {}
	__vmi_class_type_info::~__vmi_class_type_info() {}
}
using namespace __cxxabiv1;

/* which kind a type_info is: compare its vtable with ours */
static void* VtableOf(const void* object) { return *(void* const*)object; }

static bool SameType(const __class_type_info* a, const __class_type_info* b)
{
	return a == b || (a->__name && b->__name && !strcmp(a->__name[0] == '*' ? a->__name + 1 : a->__name,
	                                                    b->__name[0] == '*' ? b->__name + 1 : b->__name));
}

/* find Target inside an object of type Type at Object; returns the address or null */
static const void* FindBase(const __class_type_info* type, const void* object, const __class_type_info* target)
{
	if (SameType(type, target)) return object;
	static __si_class_type_info si;
	static __vmi_class_type_info vmi;
	void* vt = VtableOf(type);
	if (vt == VtableOf(&si)) {
		auto s = static_cast<const __si_class_type_info*>(type);
		return FindBase(s->__base, object, target);
	}
	if (vt == VtableOf(&vmi)) {
		auto v = static_cast<const __vmi_class_type_info*>(type);
		for (unsigned i = 0; i < v->__base_count; i++) {
			long of = v->BaseInfo[i].__offset_flags;
			if (!(of & 2)) continue;                       /* not public */
			if (of & 1) continue;                          /* virtual bases: the game has none */
			auto r = FindBase(v->BaseInfo[i].__base, static_cast<const char*>(object) + (of >> 8), target);
			if (r) return r;
		}
	}
	return nullptr;
}

extern "C" void* __dynamic_cast(const void* src, const __class_type_info* srcType, const __class_type_info* dstType,
                                std::ptrdiff_t hint)
{
	(void)srcType; (void)hint;
	if (!src) return nullptr;
	auto vptr = *static_cast<const std::ptrdiff_t* const*>(src);
	std::ptrdiff_t toTop = vptr[-2];
	auto whole = static_cast<const char*>(src) + toTop;
	auto wholeType = reinterpret_cast<const __class_type_info*>(vptr[-1]);
	return const_cast<void*>(FindBase(wholeType, whole, dstType));
}
