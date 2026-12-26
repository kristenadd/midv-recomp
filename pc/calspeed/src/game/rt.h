// The ground the ported game code stands on: its records keep the layout they had on the board, in one 8 MB block, and point at
// each other with 32-bit numbers. P<T> is such a pointer. On a 32-bit machine that has the block at its old address (0x80000000)
// it is a plain pointer; elsewhere the block's base is added.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace game {

typedef int8_t undefined1_s;
typedef uint8_t undefined1, undefined, byte, uchar;
typedef uint16_t undefined2, ushort;
typedef uint32_t uint;
typedef int64_t longlong;
typedef uint64_t ulonglong;

constexpr uint32_t kRamSize = 0x800000;
#if defined(CS_FIXED_RAM)
inline uint8_t *host(uint32_t a) { return reinterpret_cast<uint8_t *>(uintptr_t(a)); }
inline uint32_t guest(const void *p) { return uint32_t(uintptr_t(p)); }
#else
extern uint8_t *g_ram;                                             // address 0x80000000
inline uint8_t *host(uint32_t a) { return g_ram + (a & (kRamSize - 1)); }
inline uint32_t guest(const void *p) { return 0x80000000u + uint32_t(static_cast<const uint8_t *>(p) - g_ram); }
#endif

template <class A, class B> inline A bits(B b) { static_assert(sizeof(A) == sizeof(B)); A a; std::memcpy(&a, &b, sizeof a); return a; }

template <class T> struct P;
// four bytes that may be a number or a float: they pass between the two unchanged
struct undefined4
{
	uint32_t v;
	undefined4() = default;
	template <class T, std::enable_if_t<std::is_integral_v<T>, int> = 0> undefined4(T x) : v(uint32_t(x)) {}
	undefined4(float f) : v(bits<uint32_t>(f)) {}
	template <class T> undefined4(P<T> p) : v(p.a) {}
	template <class T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>, int> = 0> operator T() const { return T(int32_t(v)); }
	operator float() const { return bits<float>(v); }
	explicit operator bool() const { return v != 0; }
	bool operator==(undefined4 o) const { return v == o.v; }
	bool operator!=(undefined4 o) const { return v != o.v; }
};
struct undefined8
{
	uint64_t v;
	undefined8() = default;
	template <class T, std::enable_if_t<std::is_integral_v<T>, int> = 0> undefined8(T x) : v(uint64_t(int64_t(x))) {}
	undefined8(undefined4 x) : v(uint64_t(int64_t(int32_t(x.v)))) {}
	undefined8(double f) : v(bits<uint64_t>(f)) {}
	template <class T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>, int> = 0> operator T() const { return T(v); }
	operator undefined4() const { return undefined4(uint32_t(v)); }
	operator double() const { return bits<double>(v); }
	explicit operator bool() const { return v != 0; }
	bool operator==(undefined8 o) const { return v == o.v; }
	bool operator!=(undefined8 o) const { return v != o.v; }
};

// sums with such a value treat it as the number it holds
#define CS_OP(op) \
	template <class T, std::enable_if_t<std::is_integral_v<T>, int> = 0> inline auto operator op(undefined4 a, T b) { return int32_t(a.v) op b; } \
	template <class T, std::enable_if_t<std::is_integral_v<T>, int> = 0> inline auto operator op(T a, undefined4 b) { return a op int32_t(b.v); } \
	template <class T, std::enable_if_t<std::is_integral_v<T>, int> = 0> inline auto operator op(undefined8 a, T b) { return int64_t(a.v) op b; } \
	template <class T, std::enable_if_t<std::is_integral_v<T>, int> = 0> inline auto operator op(T a, undefined8 b) { return a op int64_t(b.v); }
CS_OP(+) CS_OP(-) CS_OP(*) CS_OP(/) CS_OP(%) CS_OP(&) CS_OP(|) CS_OP(^) CS_OP(<<) CS_OP(>>) CS_OP(<) CS_OP(>) CS_OP(<=) CS_OP(>=) CS_OP(==) CS_OP(!=)
#undef CS_OP

struct CodeP;
template <class T> struct P
{
	uint32_t a;
	P() = default;
	constexpr P(uint32_t x, int) : a(x) {}
	template <class I, std::enable_if_t<std::is_integral_v<I>, int> = 0> constexpr explicit P(I x) : a(uint32_t(x)) {}
	explicit P(undefined4 x) : a(x.v) {}
	explicit P(undefined8 x) : a(uint32_t(x.v)) {}
	explicit P(CodeP x);
	template <class U> constexpr P(P<U> o) : a(o.a) {}
	T &operator*() const { return *reinterpret_cast<T *>(host(a)); }
	T *operator->() const { return reinterpret_cast<T *>(host(a)); }
	template <class I> T &operator[](I i) const { return *reinterpret_cast<T *>(host(a + uint32_t(int32_t(i)) * uint32_t(sizeof(T)))); }
	template <class I, std::enable_if_t<std::is_integral_v<I>, int> = 0> P operator+(I i) const { return P(a + uint32_t(i) * uint32_t(sizeof(T)), 0); }
	template <class I, std::enable_if_t<std::is_integral_v<I>, int> = 0> P operator-(I i) const { return P(a - uint32_t(i) * uint32_t(sizeof(T)), 0); }
	template <class U> int operator-(P<U> o) const { return int(a - o.a) / int(sizeof(T)); }
	P &operator+=(int i) { a += uint32_t(i) * uint32_t(sizeof(T)); return *this; }
	P &operator-=(int i) { a -= uint32_t(i) * uint32_t(sizeof(T)); return *this; }
	P operator++(int) { P o = *this; a += uint32_t(sizeof(T)); return o; }
	template <class I, std::enable_if_t<std::is_integral_v<I> && !std::is_same_v<I, bool>, int> = 0> explicit operator I() const { return I(int32_t(a)); }
	explicit operator undefined4() const { return undefined4(a); }
	explicit operator undefined8() const { return undefined8(int32_t(a)); }
	explicit operator bool() const { return a != 0; }
	template <class U> bool operator==(P<U> o) const { return a == o.a; }
	template <class U> bool operator!=(P<U> o) const { return a != o.a; }
	template <class U> bool operator<(P<U> o) const { return a < o.a; }
	template <class U> bool operator<=(P<U> o) const { return a <= o.a; }
	template <class U> bool operator>(P<U> o) const { return a > o.a; }
};
template <> struct P<void>
{
	uint32_t a;
	P() = default;
	constexpr P(uint32_t x, int) : a(x) {}
	template <class I, std::enable_if_t<std::is_integral_v<I>, int> = 0> constexpr explicit P(I x) : a(uint32_t(x)) {}
	explicit P(undefined4 x) : a(x.v) {}
	explicit P(undefined8 x) : a(uint32_t(x.v)) {}
	template <class U> constexpr P(P<U> o) : a(o.a) {}
	template <class I, std::enable_if_t<std::is_integral_v<I> && !std::is_same_v<I, bool>, int> = 0> explicit operator I() const { return I(int32_t(a)); }
	explicit operator undefined4() const { return undefined4(a); }
	explicit operator undefined8() const { return undefined8(int32_t(a)); }
	bool operator==(P o) const { return a == o.a; }
	bool operator!=(P o) const { return a != o.a; }
};
struct FILE;

// a call through a pointer: the arguments as the board passed them, the function found by its old address (calls.cpp)
struct Args { uint64_t i[10]; float f[4]; int ni, nf; };
uint64_t call(uint32_t address, const Args &a);
struct CodeP
{
	uint32_t a;
	CodeP() = default;
	template <class I, std::enable_if_t<std::is_integral_v<I>, int> = 0> explicit CodeP(I x) : a(uint32_t(x)) {}
	explicit CodeP(undefined4 x) : a(x.v) {}
	explicit CodeP(undefined8 x) : a(uint32_t(x.v)) {}
	template <class U> CodeP(P<U> x) : a(x.a) {}
	bool operator==(CodeP o) const { return a == o.a; }
	bool operator!=(CodeP o) const { return a != o.a; }
	template <class I, std::enable_if_t<std::is_integral_v<I>, int> = 0> explicit operator I() const { return I(int32_t(a)); }
	explicit operator undefined4() const { return undefined4(a); }
	CodeP operator*() const { return *this; }
	template <class... T> undefined8 operator()(T... t) const { Args x{}; (put(x, t), ...); return undefined8(call(a, x)); }
private:
	static void put(Args &x, float v) { x.f[x.nf++] = v; x.ni++; }
	template <class T> static void put(Args &x, T v) { x.i[x.ni++] = uint64_t(longlong(v)); x.nf = 9; }
};
template <class T> P<T>::P(CodeP x) : a(x.a) {}

// casts that keep the bits
struct bitf
{
	float f;
	template <class T, std::enable_if_t<std::is_integral_v<T>, int> = 0> explicit bitf(T x) : f(bits<float>(uint32_t(x))) {}
	explicit bitf(undefined4 x) : f(bits<float>(x.v)) {}
	explicit bitf(undefined8 x) : f(bits<float>(uint32_t(x.v))) {}
	template <class T> explicit bitf(P<T> x) : f(bits<float>(x.a)) {}
	operator float() const { return f; }
};
struct bitd
{
	double f;
	explicit bitd(uint64_t x) : f(bits<double>(x)) {}
	explicit bitd(undefined8 x) : f(bits<double>(x.v)) {}
	operator double() const { return f; }
};
template <class T> struct biti
{
	uint64_t v;
	explicit biti(float f) : v(uint64_t(int64_t(bits<int32_t>(f)))) {}
	explicit biti(double f) : v(bits<uint64_t>(f)) {}
	operator T() const { if constexpr (std::is_integral_v<T>) return T(v); else return T(uint32_t(v)); }
	auto &operator*() const { return *T(uint32_t(v)); }
	template <class U> bool operator!=(P<U> o) const { return uint32_t(v) != o.a; }
	template <class U> bool operator==(P<U> o) const { return uint32_t(v) == o.a; }
	template <class U> explicit operator P<U>() const { return P<U>(uint32_t(v)); }
};

// the memory a function's own records lie in, as on the board (they are passed on by address)
extern uint32_t g_sp;
struct Frame { uint32_t top; explicit Frame(uint32_t n) : top(g_sp) { g_sp -= n; } ~Frame() { g_sp = top; } };

#define G(T, a) (*P<T>(uint32_t(a), 0))
#define A(T, a) (P<T>(uint32_t(a), 0))
inline float ABS(float v) { return std::fabs(v); }
inline double ABS(double v) { return std::fabs(v); }
inline float SQRT(float v) { return std::sqrt(v); }
inline double SQRT(double v) { return std::sqrt(v); }
template <class H, class L> inline undefined8 CONCAT44(H h, L l)
{
	undefined4 a(h), b(l);
	return undefined8(uint64_t(a.v) << 32 | b.v);
}
inline float SUB84(double v, int) { return float(v); }
void trap(int code);
template <class T> inline T num(T v) { return v; }                       // what a switch looks at
inline int num(undefined4 v) { return int(v.v); }
constexpr uint32_t kAllOnes = 0xffffffff, kAllButSign = 0x7fffffff;   // seen by the decompiler as numbers that are none

}   // namespace game
