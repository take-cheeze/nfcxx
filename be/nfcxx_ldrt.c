/* Path B support library for `long double` (docs/notes/pathb-longdouble.md).

   QBE has no 80-bit type, so Path B (be/nfcxx_ir.c) keeps every `long double` value in a 16-byte, 16-aligned memory
   object, in the x86-64 System V layout (the x87 extended format in the low 10 bytes; libc, libm and libstdc++ read and
   write the same bytes), and turns each operation on one into a call of a function in this file. The functions are
   compiled by gcc, which does the arithmetic with the x87 unit itself, so results are bit for bit those of a program
   built by gcc; the "soft" part is only that the compiler back end never sees the type.

   Calling convention of the helpers: results are written through the first parameter (a pointer to a 16-byte object, the
   unused 6 bytes zeroed), operands are passed by pointer, predicates and integer results are returned in eax/rax,
   float and double travel in xmm registers. None of this is visible to other code.

   Build: scripts/pathb-ldrt.rb (gcc -O2 -c, archived as libnfcxxld.a, linked by every Path B link step). */
/* The x87 layout is x86-64 only; the long double and _Float128 helpers below are guarded by their layout (x87 or binary128). */
/* __int128 helpers that need no x87 layout: built on any host with a 128-bit integer type (clang on arm64 too). */
/* 64-bit integers by name: `long` is 32 bits on Windows (MinGW, LLP64). A wrapper of a C function keeps that function's `long`. */
typedef long long s64;
typedef unsigned long long u64;

#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1 /* glibc's _Float128 functions (acosf128, ...): GCC 14 refuses an undeclared one */
#endif

#if defined(__SIZEOF_INT128__)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- __int128 and unsigned __int128 (docs/notes/pathb-int128.md) ----

   The same scheme as long double: a 128-bit integer is a 16-byte object in memory, and every operation on one is a call
   of a function here, compiled by gcc. The arithmetic is gcc's own: `a / b` on __int128 is a call of libgcc's __divti3
   (a zero divisor traps there, as in a program built by gcc), a conversion to or from a floating type is the libgcc
   conversion, and the wrapping of + - * is the two's complement one. Operands are pointers to the objects; a result is
   written through the first pointer (all 16 bytes); predicates return int; the checked conversions from a floating type
   abort on a NaN or a value that does not fit, like the IR's cf2i on the other integer types. Objects are read and written
   with memcpy, so no alignment is assumed of them. Build: the same archive (scripts/pathb-ldrt.rb). */
typedef unsigned __int128 u128;
typedef __int128 s128;

static u128 i128_rd(const void *p) { u128 v; memcpy(&v, p, sizeof v); return v; }
static void i128_wr(void *p, u128 v) { memcpy(p, &v, sizeof v); }
#define I128_BIN(name, expr) void __nfcxx_i128_##name(void *d, const void *a, const void *b) { \
  u128 x = i128_rd(a), y = i128_rd(b); (void)x; (void)y; i128_wr(d, (expr)); }

I128_BIN(add, x + y)
I128_BIN(sub, x - y)
I128_BIN(mul, x * y)
I128_BIN(and, x & y)
I128_BIN(or, x | y)
I128_BIN(xor, x ^ y)
I128_BIN(div_s, (u128)((s128)x / (s128)y))
I128_BIN(rem_s, (u128)((s128)x % (s128)y))
I128_BIN(div_u, x / y)
I128_BIN(rem_u, x % y)

void __nfcxx_i128_neg(void *d, const void *a) { i128_wr(d, -i128_rd(a)); }
void __nfcxx_i128_not(void *d, const void *a) { i128_wr(d, ~i128_rd(a)); }

/* shifts: a count outside 0 .. 127 aborts (the IR's cshl and cshr rule) */
static void i128_check_count(s64 n) { if (n < 0 || n > 127) abort(); }
void __nfcxx_i128_shl(void *d, const void *a, s64 n) { i128_check_count(n); i128_wr(d, i128_rd(a) << n); }
void __nfcxx_i128_shr_s(void *d, const void *a, s64 n) { i128_check_count(n); i128_wr(d, (u128)((s128)i128_rd(a) >> n)); }
void __nfcxx_i128_shr_u(void *d, const void *a, s64 n) { i128_check_count(n); i128_wr(d, i128_rd(a) >> n); }

/* GCC's type-generic bit built-ins on a 128-bit value (__builtin_clzg and friends): clz and ctz give 128 for 0 (the
   caller takes the fallback there), popcount and parity count the bits of both halves */
int __nfcxx_i128_clz(const void *a)
{
  u128 v = i128_rd(a);
  u64 hi = (u64)(v >> 64), lo = (u64)v;
  if (hi) return __builtin_clzll(hi);
  if (lo) return 64 + __builtin_clzll(lo);
  return 128;
}
int __nfcxx_i128_ctz(const void *a)
{
  u128 v = i128_rd(a);
  u64 hi = (u64)(v >> 64), lo = (u64)v;
  if (lo) return __builtin_ctzll(lo);
  if (hi) return 64 + __builtin_ctzll(hi);
  return 128;
}
int __nfcxx_i128_popcount(const void *a)
{
  u128 v = i128_rd(a);
  return __builtin_popcountll((u64)(v >> 64)) + __builtin_popcountll((u64)v);
}
/* the count of a shift given as a 128-bit value: -1 when it does not fit a long (the count check then aborts) */
s64 __nfcxx_i128_count(const void *a)
{
  s128 v = (s128)i128_rd(a);
  if (v < 0 || v > (s128)((u64)-1 >> 1)) return -1;
  return (s64)v;
}

int __nfcxx_i128_eq(const void *a, const void *b) { return i128_rd(a) == i128_rd(b); }
int __nfcxx_i128_ne(const void *a, const void *b) { return i128_rd(a) != i128_rd(b); }
int __nfcxx_i128_lt_s(const void *a, const void *b) { return (s128)i128_rd(a) < (s128)i128_rd(b); }
int __nfcxx_i128_le_s(const void *a, const void *b) { return (s128)i128_rd(a) <= (s128)i128_rd(b); }
int __nfcxx_i128_lt_u(const void *a, const void *b) { return i128_rd(a) < i128_rd(b); }
int __nfcxx_i128_le_u(const void *a, const void *b) { return i128_rd(a) <= i128_rd(b); }
int __nfcxx_i128_nz(const void *a) { return i128_rd(a) != 0; }

void __nfcxx_i128_from_s64(void *d, s64 v) { i128_wr(d, (u128)(s128)v); }
void __nfcxx_i128_from_u64(void *d, u64 v) { i128_wr(d, (u128)v); }
/* the low 64 bits (a conversion to a narrower integer type is the IR's iconv of this) */
u64 __nfcxx_i128_lo64(const void *a) { return (u64)i128_rd(a); }

/* Bit-fields of 128-bit type: the field is bits off .. off+width-1 of the object at base (bit 0 is the lowest bit of
   base[0]); bfget extracts it (sign-extended when sgn), bfset replaces it with the low width bits of *val. */
void __nfcxx_i128_bfget(void *d, const unsigned char *base, u64 off, int width, int sgn)
{
  u128 v = 0;
  int i;
  for (i = 0; i < width; i++) {
    u64 b = off + (u64)i;
    if ((base[b >> 3] >> (b & 7)) & 1) v |= (u128)1 << i;
  }
  if (sgn && width > 0 && width < 128 && ((v >> (width - 1)) & 1)) v |= ~(u128)0 << width;
  i128_wr(d, v);
}
void __nfcxx_i128_bfset(unsigned char *base, u64 off, int width, const void *val)
{
  u128 v = i128_rd(val);
  int i;
  for (i = 0; i < width; i++) {
    u64 b = off + (u64)i;
    unsigned char m = (unsigned char)(1u << (b & 7));
    if ((v >> i) & 1) base[b >> 3] |= m;
    else base[b >> 3] &= (unsigned char)~m;
  }
}

#endif /* defined(__SIZEOF_INT128__) */

#if defined(__SIZEOF_INT128__)
/* Conversions between the 128-bit integers and the floating types, and copies: on every host with a 128-bit integer
   type (x86-64, arm64 Linux, Apple arm64, where long double is a double). A long double is its host's own: the x87
   extended value in the low 10 bytes of a 16-byte object on x86-64, else the whole long double. */
#include <math.h>
#include <string.h>
typedef long double ld;
#if defined(__x86_64__)
#define NFCXX_LD_BYTES 10
#else
#define NFCXX_LD_BYTES sizeof(ld)
#endif

/* conversions to floating types: the libgcc ones (__floattidf, __floatuntidf, __floattixf, __floatuntixf, ...) */
float __nfcxx_i128_to_f32_s(const void *a) { return (float)(s128)i128_rd(a); }
float __nfcxx_i128_to_f32_u(const void *a) { return (float)i128_rd(a); }
double __nfcxx_i128_to_f64_s(const void *a) { return (double)(s128)i128_rd(a); }
double __nfcxx_i128_to_f64_u(const void *a) { return (double)i128_rd(a); }
void __nfcxx_i128_to_ld_s(void *d, const void *a)
{
  ld v = (ld)(s128)i128_rd(a);
  memset(d, 0, 16);
  memcpy(d, &v, NFCXX_LD_BYTES);
}
void __nfcxx_i128_to_ld_u(void *d, const void *a)
{
  ld v = (ld)i128_rd(a);
  memset(d, 0, 16);
  memcpy(d, &v, NFCXX_LD_BYTES);
}

/* conversions from floating types, truncating toward zero; a NaN or a value outside the type aborts. The bounds are
   the powers of two 2^127 (signed) and 2^128 (unsigned), exact in long double. */
static void i128_from_ld(void *d, ld x, int sgn)
{
  ld t = truncl(x);
  ld lim = ldexpl(1.0L, sgn ? 127 : 128);
  if (sgn) {
    if (!(t >= -lim && t < lim)) abort();
    i128_wr(d, (u128)(s128)t);
  } else {
    if (!(t >= 0 && t < lim)) abort();
    i128_wr(d, (u128)t);
  }
}
void __nfcxx_i128_from_f32_s(void *d, float x) { i128_from_ld(d, (ld)x, 1); }
void __nfcxx_i128_from_f32_u(void *d, float x) { i128_from_ld(d, (ld)x, 0); }
void __nfcxx_i128_from_f64_s(void *d, double x) { i128_from_ld(d, (ld)x, 1); }
void __nfcxx_i128_from_f64_u(void *d, double x) { i128_from_ld(d, (ld)x, 0); }
void __nfcxx_i128_from_ld_s(void *d, const void *a)
{
  ld x = 0;
  memcpy(&x, a, NFCXX_LD_BYTES);
  i128_from_ld(d, x, 1);
}
void __nfcxx_i128_from_ld_u(void *d, const void *a)
{
  ld x = 0;
  memcpy(&x, a, NFCXX_LD_BYTES);
  i128_from_ld(d, x, 0);
}

void __nfcxx_i128_copy(void *d, const void *a) { i128_wr(d, i128_rd(a)); }

#endif /* defined(__SIZEOF_INT128__) */

/* ---- long double arithmetic, comparison and conversion (x87 or binary128 layout) ----
   Built where long double is the x87 extended format (x86-64, NFCXX_LD_BYTES = 10) or IEEE binary128 (__LDBL_MANT_DIG__ ==
   113, e.g. aarch64 Linux, NFCXX_LD_BYTES = 16). Was x86-64 only; the binary128 case is needed for the same helper names.
   Not built where long double is a double (Apple arm64), so that archive is unchanged. */
#if (defined(__SIZEOF_INT128__) && defined(__x86_64__)) || __LDBL_MANT_DIG__ == 113
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef long double ld;
#ifndef NFCXX_LD_BYTES /* no __int128, so the section above did not define it */
#define NFCXX_LD_BYTES sizeof(ld)
#endif

#if defined(__x86_64__) && !defined(_WIN32)
/* The x87 register of a long double result (SysV: class X87, returned in st(0)). Path A (cproc) calls the push helper
   before a return and the pop helper after a call of a function that returns a long double; nothing else touches the
   x87 stack in between. x86-64 only: there is no x87 stack on other targets. */
__asm__(".text\n"
        ".globl __nfcxx_ld_push\n"
        "__nfcxx_ld_push:\n"
        "\tfldt (%rdi)\n"
        "\tret\n"
        ".globl __nfcxx_ld_pop\n"
        "__nfcxx_ld_pop:\n"
        "\tfstpt (%rdi)\n"
        "\tret\n");
#endif

/* the NFCXX_LD_BYTES bytes of the value are copied, not stored as an ld: gcc treats `*(d) = pv_` as a 16-byte store, drops
   the memset of the padding bytes and leaves them unwritten. The bytes are the x87 ones (10) or the binary128 ones (16). */
#define PUT(d, v) do { ld pv_ = (v); memset((d), 0, 16); memcpy((d), &pv_, NFCXX_LD_BYTES); } while (0)

void __nfcxx_ld_add(ld *d, const ld *a, const ld *b) { PUT(d, *a + *b); }
void __nfcxx_ld_sub(ld *d, const ld *a, const ld *b) { PUT(d, *a - *b); }
void __nfcxx_ld_mul(ld *d, const ld *a, const ld *b) { PUT(d, *a * *b); }
void __nfcxx_ld_div(ld *d, const ld *a, const ld *b) { PUT(d, *a / *b); }
void __nfcxx_ld_neg(ld *d, const ld *a) { PUT(d, -*a); }

int __nfcxx_ld_eq(const ld *a, const ld *b) { return *a == *b; }
int __nfcxx_ld_ne(const ld *a, const ld *b) { return *a != *b; }
int __nfcxx_ld_lt(const ld *a, const ld *b) { return *a < *b; }
int __nfcxx_ld_le(const ld *a, const ld *b) { return *a <= *b; }
int __nfcxx_ld_gt(const ld *a, const ld *b) { return *a > *b; }
int __nfcxx_ld_ge(const ld *a, const ld *b) { return *a >= *b; }
/* the value as a condition (!= 0; a NaN is true) */
int __nfcxx_ld_nz(const ld *a) { return *a != 0; }

void __nfcxx_ld_from_s64(ld *d, s64 v) { PUT(d, (ld)v); }
void __nfcxx_ld_from_u64(ld *d, u64 v) { PUT(d, (ld)v); }
void __nfcxx_ld_from_f32(ld *d, float v) { PUT(d, (ld)v); }
void __nfcxx_ld_from_f64(ld *d, double v) { PUT(d, (ld)v); }
float __nfcxx_ld_to_f32(const ld *a) { return (float)*a; }
double __nfcxx_ld_to_f64(const ld *a) { return (double)*a; }

/* Checked conversion to an integer type of BITS bits, like the `cf2i` operation of the IR on float and double: it traps
   (abort) on a NaN and when the truncated value does not fit. */
#ifdef NFCXX_FLOAT_TO_INT_X86
/* The x86-64 results instead of the abort (the stage-2 front end, scripts/selfhost-cpfe.rb): a value that does not fit, or a
   NaN, gives what the x87 `fistp` gives, the "integer indefinite" (the minimum of the type; for unsigned, its low bits). */
s64 __nfcxx_ld_to_s(const ld *a, int bits)
{
  ld t = truncl(*a);
  ld hi = ldexpl(1.0L, bits - 1);
  if (!(t >= -hi && t < hi)) return (s64)(0ULL - ((u64)1 << (bits - 1)));
  return (s64)t;
}

u64 __nfcxx_ld_to_u(const ld *a, int bits)
{
  ld t = truncl(*a);
  ld hi = ldexpl(1.0L, bits);
  u64 mask = bits >= 64 ? ~0ULL : ((u64)1 << bits) - 1;
  if (!(t >= 0 && t < hi)) return ((u64)1 << 63) & mask;
  return (u64)t;
}
#elif defined(__riscv) && __riscv_xlen == 32
/* newlib has no truncl or ldexpl for a binary128 long double: the bounds are made from integers, the conversion is libgcc's */
static ld ld_pow2(int n) { ld v = 1; while (n-- > 0) v *= 2; return v; }

s64 __nfcxx_ld_to_s(const ld *a, int bits)
{
  ld hi = ld_pow2(bits - 1);
  if (!(*a > -hi - 1 && *a < hi)) abort();
  return (s64)*a;
}

u64 __nfcxx_ld_to_u(const ld *a, int bits)
{
  ld hi = ld_pow2(bits);
  if (!(*a > -1 && *a < hi)) abort();
  return (u64)*a;
}
#else
s64 __nfcxx_ld_to_s(const ld *a, int bits)
{
  ld t = truncl(*a);
  ld hi = ldexpl(1.0L, bits - 1);
  if (!(t >= -hi && t < hi)) abort();
  return (s64)t;
}

u64 __nfcxx_ld_to_u(const ld *a, int bits)
{
  ld t = truncl(*a);
  ld hi = ldexpl(1.0L, bits);
  if (!(t >= 0 && t < hi)) abort();
  return (u64)t;
}
#endif

/* va_arg(ap, long double): on x86-64 the argument is 16 bytes in the overflow area. AP is the address of the va_list object.
   A va_list parameter would be that address on x86-64 only, where the type is an array: on AAPCS64 it is a struct, the callee's
   own copy, so the caller's list did not move on and each va_arg read the same argument. */
void __nfcxx_ld_vaarg(ld *d, va_list *ap) { PUT(d, va_arg(*ap, ld)); }

/* __builtin_fpclassify(nan, inf, normal, subnormal, zero, x) with the values of <math.h>'s constants. */
int __nfcxx_ld_fpclassify(const ld *a) { return fpclassify(*a); }
int __nfcxx_ld_isnormal(const ld *a) { return isnormal(*a); }
int __nfcxx_ld_isunordered(const ld *a, const ld *b) { return isunordered(*a, *b); }
#endif /* long double helpers */

/* ---- _Float128 (docs/notes/pathb-float128.md) ----
   Built where long double is x87 (x86-64) or binary128 (__LDBL_MANT_DIG__ == 113, e.g. aarch64 Linux): the conversions
   to and from a long double object use NFCXX_LD_BYTES. Moved out of the x86-64 block; only the C-ABI wrappers stay x86-64.

   The same scheme again: a _Float128 is a 16-byte object in memory, the IEEE binary128 bits that gcc and EDG use, and every
   operation on one is a call of a function here, compiled by gcc. gcc has no hardware quad precision on x86-64, so
   `a + b` on _Float128 is a call of libgcc's __addtf3, `(long double)x` is __trunctfxf2, `(long)x` is __fixtfdi, and so on:
   the results are libgcc's own, bit for bit. Operands are pointers to the objects, a result is written through the first
   pointer (all 16 bytes), predicates return int, and the checked conversions abort on a NaN or a value that does not fit
   (the cf2i rule of the IR). The only C-ABI code is the wrappers at the end (__nfcxx_f128w_*), the one place a _Float128
   goes through an SSE register. */
#if defined(__SIZEOF_INT128__) && (defined(__x86_64__) || (__LDBL_MANT_DIG__ == 113 && defined(__FLT128_MANT_DIG__)))
typedef _Float128 f128;

static f128 f128_rd(const void *p) { f128 v; memcpy(&v, p, sizeof v); return v; }
static void f128_wr(void *p, f128 v) { memcpy(p, &v, sizeof v); }

#define F128_BIN(name, op) void __nfcxx_f128_##name(void *d, const void *a, const void *b) { \
  f128_wr(d, f128_rd(a) op f128_rd(b)); }
F128_BIN(add, +)
F128_BIN(sub, -)
F128_BIN(mul, *)
F128_BIN(div, /)
void __nfcxx_f128_neg(void *d, const void *a) { f128_wr(d, -f128_rd(a)); }

int __nfcxx_f128_eq(const void *a, const void *b) { return f128_rd(a) == f128_rd(b); }
int __nfcxx_f128_ne(const void *a, const void *b) { return f128_rd(a) != f128_rd(b); }
int __nfcxx_f128_lt(const void *a, const void *b) { return f128_rd(a) < f128_rd(b); }
int __nfcxx_f128_le(const void *a, const void *b) { return f128_rd(a) <= f128_rd(b); }
int __nfcxx_f128_gt(const void *a, const void *b) { return f128_rd(a) > f128_rd(b); }
int __nfcxx_f128_ge(const void *a, const void *b) { return f128_rd(a) >= f128_rd(b); }
int __nfcxx_f128_nz(const void *a) { return f128_rd(a) != 0; }

void __nfcxx_f128_from_s64(void *d, s64 v) { f128_wr(d, (f128)v); }
void __nfcxx_f128_from_u64(void *d, u64 v) { f128_wr(d, (f128)v); }
void __nfcxx_f128_from_s128(void *d, const void *a) { f128_wr(d, (f128)(s128)i128_rd(a)); }
void __nfcxx_f128_from_u128(void *d, const void *a) { f128_wr(d, (f128)i128_rd(a)); }
void __nfcxx_f128_from_f32(void *d, float v) { f128_wr(d, (f128)v); }
void __nfcxx_f128_from_f64(void *d, double v) { f128_wr(d, (f128)v); }
/* from and to a long double object (NFCXX_LD_BYTES of it: x87 layout in the low 10 on x86-64, else all 16): libgcc's
   __extendxftf2 and __trunctfxf2 on x86-64, and the identity on a binary128 long double */
void __nfcxx_f128_from_ld(void *d, const void *a)
{
  ld x = 0;
  memcpy(&x, a, NFCXX_LD_BYTES);
  f128_wr(d, (f128)x);
}
void __nfcxx_f128_to_ld(void *d, const void *a)
{
  ld v = (ld)f128_rd(a);
  memset(d, 0, 16);
  memcpy(d, &v, NFCXX_LD_BYTES);
}
/* from a _Float128 to a long double object (libgcc's __trunctfxf2): the conversion cproc emits between the two soft types */
void __nfcxx_ld_from_f128(void *d, const void *a)
{
  ld v = (ld)f128_rd(a);
  memset(d, 0, 16);
  memcpy(d, &v, NFCXX_LD_BYTES);
}
float __nfcxx_f128_to_f32(const void *a) { return (float)f128_rd(a); }
double __nfcxx_f128_to_f64(const void *a) { return (double)f128_rd(a); }

/* Checked conversions to an integer type of BITS (at most 64) bits: the value truncated toward zero must fit, else abort.
   The bounds are exact in _Float128 (hi is a power of two below 2^65). For the signed case the test is x > -hi - 1 (or
   x >= -hi, which covers -2^127 exactly in the 128-bit variant below). */
#ifdef NFCXX_FLOAT_TO_INT_X86
/* The x86-64 results instead of the abort (the stage-2 front end, scripts/selfhost-cpfe.rb): the libgcc conversions
   saturate. A NaN or a value above the maximum gives the maximum, a value below the minimum the minimum; for unsigned, a
   negative value gives 0 and a NaN or a value above the maximum gives the maximum. Checked against gcc on x86-64. */
s64 __nfcxx_f128_to_s(const void *a, int bits)
{
  f128 x = f128_rd(a);
  f128 hi = (f128)((u128)1 << (bits - 1));
  if (!(x < hi)) return (s64)(((u128)1 << (bits - 1)) - 1);
  if (x < -hi) return (s64)(0ULL - ((u64)1 << (bits - 1)));
  return (s64)x;
}

u64 __nfcxx_f128_to_u(const void *a, int bits)
{
  f128 x = f128_rd(a);
  f128 hi = (f128)((u128)1 << bits);
  if (x < 0) return 0;
  if (!(x < hi)) return bits >= 64 ? ~0ULL : ((u64)1 << bits) - 1;
  return (u64)x;
}
#else
s64 __nfcxx_f128_to_s(const void *a, int bits)
{
  f128 x = f128_rd(a);
  f128 hi = (f128)((u128)1 << (bits - 1));
  if (!((x >= -hi) || (x > -hi - 1)) || !(x < hi)) abort();
  return (s64)x;
}

u64 __nfcxx_f128_to_u(const void *a, int bits)
{
  f128 x = f128_rd(a);
  f128 hi = (f128)((u128)1 << bits);
  if (!(x > -1 && x < hi)) abort();
  return (u64)x;
}
#endif

/* the 128-bit integer conversions (the IR's from/to of __int128 with a floating type; see the i128 helpers above) */
void __nfcxx_i128_from_f128_s(void *d, const void *a)
{
  f128 x = f128_rd(a);
  f128 hi = (f128)((u128)1 << 127);
#ifdef NFCXX_FLOAT_TO_INT_X86
  if (!(x < hi)) { i128_wr(d, ((u128)1 << 127) - 1); return; }   /* saturates, as __nfcxx_f128_to_s */
  if (x < -hi) { i128_wr(d, (u128)1 << 127); return; }
#else
  if (!((x >= -hi) || (x > -hi - 1)) || !(x < hi)) abort();
#endif
  i128_wr(d, (u128)(s128)x);
}
void __nfcxx_i128_from_f128_u(void *d, const void *a)
{
  f128 x = f128_rd(a);
  f128 hi = (f128)((u128)1 << 127) * 2;
#ifdef NFCXX_FLOAT_TO_INT_X86
  if (x < 0) { i128_wr(d, 0); return; }
  if (!(x < hi)) { i128_wr(d, ~(u128)0); return; }
#else
  if (!(x > -1 && x < hi)) abort();
#endif
  i128_wr(d, (u128)x);
}
void __nfcxx_i128_to_f128_s(void *d, const void *a) { f128_wr(d, (f128)(s128)i128_rd(a)); }
void __nfcxx_i128_to_f128_u(void *d, const void *a) { f128_wr(d, (f128)i128_rd(a)); }
/* a change of signedness: the same 128 bits */

/* __builtin_fpclassify, isnormal, isnan, ... on an object (the IR's classification built-ins) */
int __nfcxx_f128_fpclassify(const void *a)
{
  f128 x = f128_rd(a);
  return __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, x);
}
int __nfcxx_f128_isnormal(const void *a) { return __builtin_isnormal(f128_rd(a)); }
int __nfcxx_f128_isnan(const void *a) { return __builtin_isnan(f128_rd(a)); }
int __nfcxx_f128_isinf(const void *a) { return __builtin_isinf_sign(f128_rd(a)) != 0; }
int __nfcxx_f128_isfinite(const void *a) { return __builtin_isfinite(f128_rd(a)); }
int __nfcxx_f128_signbit(const void *a) { return __builtin_signbit(f128_rd(a)) != 0; }
int __nfcxx_f128_isunordered(const void *a, const void *b) { return __builtin_isunordered(f128_rd(a), f128_rd(b)); }

#if defined(__x86_64__) || defined(__aarch64__)
/* ---- C-ABI wrappers for _Float128 (docs/notes/pathb-float128.md, "Calls of C functions").
   x86-64 and aarch64 (Linux): the convention they work around is the one that passes a _Float128 in a vector register
   (xmm0 on x86-64, q0 on aarch64, which QBE cannot express).

   A _Float128 is passed in one SSE register and returned in xmm0 by the C convention, which QBE cannot express. A call from
   Path B of a routine defined elsewhere with a _Float128 in its signature goes to __nfcxx_f128w_ + the routine's linkage
   name instead: the same routine with the _Float128 operands passed by pointer (an ordinary integer register) and a
   _Float128 result written through a first pointer, which the wrapper returns in rax (the hidden pointer of a memory-class
   result, which QBE's call of an aggregate result reads). A result that is a 16-byte struct of integers is returned as C
   returns it (rax:rdx), with no pointer.
   The wrapper calls the routine through a declaration with the same linkage name (__asm__ label). Only the routines listed
   in the IR (be/nfcxx_ir.c, ir_f128_wrapped) have one. */
/* std::abs(_Float128) of <cmath> reaches fabsf128 (a built-in: gcc inlines it as a sign-bit clear). A memory-class result
   is returned in rax as well as written through the hidden pointer, as the C convention of a struct requires. */
void *__nfcxx_f128w_fabsf128(void *ret, const void *a) { f128_wr(ret, __builtin_fabsf128(f128_rd(a))); return ret; }

/* The NaN and infinity built-ins that <limits> and <cmath> reach for _Float128 (nanf128, nansf128, nansq, huge_valf128). No
   libc or libquadmath function of these names is there to call, so the wrapper builds the value: the binary128 bits (the
   f128 of this file is IEEE binary128, little-endian: the low 64 bits first). A tag is the payload of the NaN, read as an
   integer by strtoull (base 0), as glibc's nan reads its n-char-sequence; an empty or unparsable tag is payload 0. A quiet
   NaN has the top mantissa bit set; a signaling NaN must have a nonzero mantissa, so with payload 0 the bit below that one is set. */
static void f128_bits_wr(void *d, unsigned long long hi, unsigned long long lo)
{
  memcpy(d, &lo, sizeof lo);
  memcpy((char *)d + 8, &hi, sizeof hi);
}
static void *f128_nan_wr(void *ret, const char *tag, int signaling)
{
  unsigned long long payload = tag != NULL ? strtoull(tag, NULL, 0) : 0;
  unsigned long long hi = 0x7fff000000000000ULL;   /* exponent all ones */
  if (!signaling) hi |= 0x0000800000000000ULL;     /* the quiet bit: the top mantissa bit */
  else if (payload == 0) hi |= 0x0000400000000000ULL;   /* as gcc's */
  f128_bits_wr(ret, hi, payload);
  return ret;
}
void *__nfcxx_f128w_nanf128(void *ret, const char *tag) { return f128_nan_wr(ret, tag, 0); }
void *__nfcxx_f128w_nansf128(void *ret, const char *tag) { return f128_nan_wr(ret, tag, 1); }
void *__nfcxx_f128w_nansq(void *ret, const char *tag) { return f128_nan_wr(ret, tag, 1); }
void *__nfcxx_f128w_huge_valf128(void *ret) { f128_bits_wr(ret, 0x7fff000000000000ULL, 0); return ret; }

void *__nfcxx_f128w_copysignf128(void *ret, const void *a, const void *b) { f128_wr(ret, __builtin_copysignf128(f128_rd(a), f128_rd(b))); return ret; }

/* MinGW's math library has no _Float128 functions, and its libstdc++ no <cmath> overloads that call them. */
#if !defined(_WIN32)
void *__nfcxx_f128w_acosf128(void *ret, const void *a) { f128_wr(ret, acosf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_acoshf128(void *ret, const void *a) { f128_wr(ret, acoshf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_asinf128(void *ret, const void *a) { f128_wr(ret, asinf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_asinhf128(void *ret, const void *a) { f128_wr(ret, asinhf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_atanf128(void *ret, const void *a) { f128_wr(ret, atanf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_atanhf128(void *ret, const void *a) { f128_wr(ret, atanhf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_cbrtf128(void *ret, const void *a) { f128_wr(ret, cbrtf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_ceilf128(void *ret, const void *a) { f128_wr(ret, ceilf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_cosf128(void *ret, const void *a) { f128_wr(ret, cosf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_coshf128(void *ret, const void *a) { f128_wr(ret, coshf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_erfcf128(void *ret, const void *a) { f128_wr(ret, erfcf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_erff128(void *ret, const void *a) { f128_wr(ret, erff128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_exp2f128(void *ret, const void *a) { f128_wr(ret, exp2f128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_expf128(void *ret, const void *a) { f128_wr(ret, expf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_expm1f128(void *ret, const void *a) { f128_wr(ret, expm1f128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_floorf128(void *ret, const void *a) { f128_wr(ret, floorf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_lgammaf128(void *ret, const void *a) { f128_wr(ret, lgammaf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_log10f128(void *ret, const void *a) { f128_wr(ret, log10f128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_log1pf128(void *ret, const void *a) { f128_wr(ret, log1pf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_log2f128(void *ret, const void *a) { f128_wr(ret, log2f128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_logbf128(void *ret, const void *a) { f128_wr(ret, logbf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_logf128(void *ret, const void *a) { f128_wr(ret, logf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_nearbyintf128(void *ret, const void *a) { f128_wr(ret, nearbyintf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_rintf128(void *ret, const void *a) { f128_wr(ret, rintf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_roundf128(void *ret, const void *a) { f128_wr(ret, roundf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_sinf128(void *ret, const void *a) { f128_wr(ret, sinf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_sinhf128(void *ret, const void *a) { f128_wr(ret, sinhf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_sqrtf128(void *ret, const void *a) { f128_wr(ret, sqrtf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_tanf128(void *ret, const void *a) { f128_wr(ret, tanf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_tanhf128(void *ret, const void *a) { f128_wr(ret, tanhf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_tgammaf128(void *ret, const void *a) { f128_wr(ret, tgammaf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_truncf128(void *ret, const void *a) { f128_wr(ret, truncf128(f128_rd(a))); return ret; }
void *__nfcxx_f128w_atan2f128(void *ret, const void *a, const void *b) { f128_wr(ret, atan2f128(f128_rd(a), f128_rd(b))); return ret; }
void *__nfcxx_f128w_fdimf128(void *ret, const void *a, const void *b) { f128_wr(ret, fdimf128(f128_rd(a), f128_rd(b))); return ret; }
void *__nfcxx_f128w_fmaxf128(void *ret, const void *a, const void *b) { f128_wr(ret, fmaxf128(f128_rd(a), f128_rd(b))); return ret; }
void *__nfcxx_f128w_fminf128(void *ret, const void *a, const void *b) { f128_wr(ret, fminf128(f128_rd(a), f128_rd(b))); return ret; }
void *__nfcxx_f128w_fmodf128(void *ret, const void *a, const void *b) { f128_wr(ret, fmodf128(f128_rd(a), f128_rd(b))); return ret; }
void *__nfcxx_f128w_hypotf128(void *ret, const void *a, const void *b) { f128_wr(ret, hypotf128(f128_rd(a), f128_rd(b))); return ret; }
void *__nfcxx_f128w_nextafterf128(void *ret, const void *a, const void *b) { f128_wr(ret, nextafterf128(f128_rd(a), f128_rd(b))); return ret; }
void *__nfcxx_f128w_powf128(void *ret, const void *a, const void *b) { f128_wr(ret, powf128(f128_rd(a), f128_rd(b))); return ret; }
void *__nfcxx_f128w_remainderf128(void *ret, const void *a, const void *b) { f128_wr(ret, remainderf128(f128_rd(a), f128_rd(b))); return ret; }
void *__nfcxx_f128w_fmaf128(void *ret, const void *a, const void *b, const void *c) { f128_wr(ret, fmaf128(f128_rd(a), f128_rd(b), f128_rd(c))); return ret; }
int __nfcxx_f128w_ilogbf128(const void *a) { return ilogbf128(f128_rd(a)); }
void *__nfcxx_f128w_ldexpf128(void *ret, const void *a, int b) { f128_wr(ret, ldexpf128(f128_rd(a), b)); return ret; }
void *__nfcxx_f128w_scalbnf128(void *ret, const void *a, int b) { f128_wr(ret, scalbnf128(f128_rd(a), b)); return ret; }
void *__nfcxx_f128w_scalblnf128(void *ret, const void *a, long b) { f128_wr(ret, scalblnf128(f128_rd(a), b)); return ret; }
void *__nfcxx_f128w_frexpf128(void *ret, const void *a, void *e) { f128_wr(ret, frexpf128(f128_rd(a), (int*)e)); return ret; }
void *__nfcxx_f128w_modff128(void *ret, const void *a, void *ip) { f128_wr(ret, modff128(f128_rd(a), (f128*)ip)); return ret; }
void *__nfcxx_f128w_remquof128(void *ret, const void *a, const void *b, void *q) { f128_wr(ret, remquof128(f128_rd(a), f128_rd(b), (int*)q)); return ret; }
long long __nfcxx_f128w_llrintf128(const void *a) { return llrintf128(f128_rd(a)); }
long long __nfcxx_f128w_llroundf128(const void *a) { return llroundf128(f128_rd(a)); }
long __nfcxx_f128w_lrintf128(const void *a) { return lrintf128(f128_rd(a)); }
long __nfcxx_f128w_lroundf128(const void *a) { return lroundf128(f128_rd(a)); }
int __nfcxx_f128w___iseqsigf128(const void *a, const void *b) { return __iseqsig(f128_rd(a), f128_rd(b)); }
int __nfcxx_f128w___issignalingf128(const void *a) { return __issignaling(f128_rd(a)); }
#endif

#if defined(__x86_64__) && !defined(_WIN32)
/* std::to_chars(char*, char*, _Float128) and its two overloads of libstdc++.so (the formatter of <format> calls them).
   x86-64 ELF only: the aarch64 libstdc++ and MinGW's have no _Float128 overloads of to_chars. */
typedef struct { char *ptr; int ec; } f128_tcres; /* std::to_chars_result: returned in rax:rdx */
f128_tcres f128_tc2(char *f, char *l, f128 v) __asm__("_ZSt8to_charsPcS_DF128_");
f128_tcres f128_tc3(char *f, char *l, f128 v, int fmt) __asm__("_ZSt8to_charsPcS_DF128_St12chars_format");
f128_tcres f128_tc4(char *f, char *l, f128 v, int fmt, int prec) __asm__("_ZSt8to_charsPcS_DF128_St12chars_formati");
f128_tcres __nfcxx_f128w__ZSt8to_charsPcS_DF128_(char *f, char *l, const void *v) { return f128_tc2(f, l, f128_rd(v)); }
f128_tcres __nfcxx_f128w__ZSt8to_charsPcS_DF128_St12chars_format(char *f, char *l, const void *v, int fmt)
{
  return f128_tc3(f, l, f128_rd(v), fmt);
}
f128_tcres __nfcxx_f128w__ZSt8to_charsPcS_DF128_St12chars_formati(char *f, char *l, const void *v, int fmt, int prec)
{
  return f128_tc4(f, l, f128_rd(v), fmt, prec);
}
#endif /* defined(__x86_64__): to_chars */

#endif /* defined(__x86_64__) || defined(__aarch64__): the C-ABI wrappers */
#endif /* _Float128 helpers */

/* ---- _Float16 (cproc qbe.c, f16binary and convertf16) ----

   A _Float16 is its IEEE binary16 pattern in an unsigned int (the low 16 bits; the upper bits are zero, and the helpers
   only read the low 16). Every operation on one is a call of a function here, on patterns. The arithmetic is done in
   float: a binary16 value is exact in float, and the float result of + - * / is correctly rounded (24 >= 2 * 11 + 2), so
   one rounding to binary16 gives the correctly rounded binary16 result, as gcc's _Float16 arithmetic does. The integer
   and double conversions round the exact value once, to nearest with ties to even. Each helper is checked against gcc
   by tests/c/float16_ops.c. */

/* binary16 to float: exact (a subnormal is man * 2^-24) */
static float f16_to_float(unsigned h)
{
  unsigned exp = h >> 10 & 31, man = h & 1023;
  unsigned u;
  float f;
  if (exp == 0) {
    f = (float)man / 16777216.0f;
    return h >> 15 ? -f : f;
  }
  u = (h >> 15) << 31 | (exp == 31 ? 255u << 23 : (exp + 112) << 23) | man << 13;
  memcpy(&f, &u, sizeof f);
  return f;
}

/* the pattern of m * 2^e2 (m > 0, sign given in bit 15), rounded to nearest, ties to even, in a format of 1 sign bit, an exponent
   of the given bias, and `bits` bits of significand */
static unsigned half_round(unsigned sign, unsigned long long m, int e2, int bits, int bias)
{
  unsigned inf = 0x7fffu >> bits << bits;
  unsigned long long q, rem, half;
  unsigned code;
  int p, E, Q, s;

  /* a sticky shift keeps the rounding of m when it has more than 62 bits (a larger shift then gives 0 below) */
  while (m >> 62) {
    e2 += 1;
    m = m >> 1 | (m & 1);
  }
  for (p = 0; m >> p > 1; ++p)
    ;
  E = p + e2;  /* the value is in [2^E, 2^(E+1)) */
  if (E > bias)
    return sign | inf;
  Q = E >= 1 - bias ? E - bits : 1 - bias - bits;  /* exponent of the last bit kept */
  s = Q - e2;  /* bits of m dropped */
  if (s <= 0) {
    q = m << -s;
  } else if (s > 62) {
    q = 0;
  } else {
    q = m >> s;
    rem = m & (1ull << s) - 1;
    half = 1ull << s - 1;
    if (rem > half || (rem == half && (q & 1)))
      ++q;
  }
  if (E >= 1 - bias)
    code = (unsigned)(((E + bias) << bits) + (q - (1ull << bits)));
  else
    code = (unsigned)q;
  return sign | (code >= inf ? inf : code);
}
static unsigned f16_round(unsigned sign, unsigned long long m, int e2) { return half_round(sign, m, e2, 10, 15); }
static unsigned bf16_round(unsigned sign, unsigned long long m, int e2) { return half_round(sign, m, e2, 7, 127); }

/* std::bfloat16_t to float: its pattern is the high half of a float's */
static float bf16_to_float(unsigned h)
{
  unsigned u = (h & 0xffff) << 16;
  float f;
  memcpy(&f, &u, sizeof f);
  return f;
}

static unsigned half_of_xmm(float x)
{
  unsigned u;
  memcpy(&u, &x, sizeof u);
  return u & 0xffff;
}

/* The operations of a 16-bit format, F: f16 (binary16) or bf16 (std::bfloat16_t; + - * / in float round correctly for it too, 24 >= 2 * 8 + 2).
   A NaN gives a quiet NaN with the top bits of its payload, as gcc's conversions do. */
#define NFCXX_HALF(F, INF, QNAN, BITS) \
static unsigned F##_from_float(float f) \
{ \
  unsigned u, exp, man; \
  memcpy(&u, &f, sizeof u); \
  exp = u >> 23 & 255; \
  man = u & 0x7fffff; \
  if (exp == 255) \
    return (u >> 16 & 0x8000) | (man ? QNAN | man >> (23 - BITS) : INF); \
  if (exp == 0) \
    return man == 0 ? u >> 16 & 0x8000 : F##_round(u >> 16 & 0x8000, man, -149) & 0xffff; \
  return F##_round(u >> 16 & 0x8000, man | 0x800000, (int)exp - 150) & 0xffff; \
} \
unsigned __nfcxx_##F##_from_f64(double x) \
{ \
  unsigned long long u, man; \
  unsigned exp, sign; \
  memcpy(&u, &x, sizeof u); \
  exp = u >> 52 & 0x7ff; \
  man = u & ((1ull << 52) - 1); \
  sign = (unsigned)(u >> 48 & 0x8000); \
  if (exp == 0x7ff) \
    return sign | (man ? QNAN | (unsigned)(man >> (52 - BITS)) : INF); \
  if (exp == 0) \
    return man == 0 ? sign : F##_round(sign, man, -1074); \
  return F##_round(sign, man | 1ull << 52, (int)exp - 1075); \
} \
unsigned __nfcxx_##F##_from_s64(s64 v) \
{ \
  unsigned long long mag = v < 0 ? 0 - (unsigned long long)v : (unsigned long long)v; \
  if (mag == 0) \
    return 0; \
  return F##_round(v < 0 ? 0x8000u : 0u, mag, 0); \
} \
unsigned __nfcxx_##F##_from_u64(u64 v) \
{ \
  if (v == 0) \
    return 0; \
  return F##_round(0, v, 0); \
} \
double __nfcxx_##F##_to_f64(unsigned h) { return (double)F##_to_float(h); } \
unsigned __nfcxx_##F##_add(unsigned a, unsigned b) { return F##_from_float(F##_to_float(a) + F##_to_float(b)); } \
unsigned __nfcxx_##F##_sub(unsigned a, unsigned b) { return F##_from_float(F##_to_float(a) - F##_to_float(b)); } \
unsigned __nfcxx_##F##_mul(unsigned a, unsigned b) { return F##_from_float(F##_to_float(a) * F##_to_float(b)); } \
unsigned __nfcxx_##F##_div(unsigned a, unsigned b) { return F##_from_float(F##_to_float(a) / F##_to_float(b)); } \
int __nfcxx_##F##_eq(unsigned a, unsigned b) { return F##_to_float(a) == F##_to_float(b); } \
int __nfcxx_##F##_ne(unsigned a, unsigned b) { return F##_to_float(a) != F##_to_float(b); } \
int __nfcxx_##F##_lt(unsigned a, unsigned b) { return F##_to_float(a) < F##_to_float(b); } \
int __nfcxx_##F##_le(unsigned a, unsigned b) { return F##_to_float(a) <= F##_to_float(b); } \
int __nfcxx_##F##_gt(unsigned a, unsigned b) { return F##_to_float(a) > F##_to_float(b); } \
int __nfcxx_##F##_ge(unsigned a, unsigned b) { return F##_to_float(a) >= F##_to_float(b); } \
/* (these two take the value itself, of class SSE: its pattern is the low 16 bits of the register that a float argument has) */ \
int __nfcxx_##F##_signbit(float x) { return half_of_xmm(x) >> 15; } \
/* (of the pattern, not of the float: a binary16 subnormal is a normal float) */ \
int __nfcxx_##F##_fpclassify(float x) \
{ \
  unsigned h = half_of_xmm(x), exp = h & INF, man = h & ~INF & 0x7fff; \
  if (exp == INF) \
    return man ? FP_NAN : FP_INFINITE; \
  return exp ? FP_NORMAL : man ? FP_SUBNORMAL : FP_ZERO; \
}

NFCXX_HALF(f16, 0x7c00u, 0x7e00u, 10)
NFCXX_HALF(bf16, 0x7f80u, 0x7fc0u, 7)

/* long double to binary16, rounded once from the exact value (x86-64: the 10 x87 bytes, as the other helpers of this file) */
#if defined(__x86_64__)
static unsigned half_from_ld(const void *a, int bits, int bias)
{
  unsigned inf = 0x7fffu >> bits << bits;
  unsigned long long m;
  unsigned short se;
  unsigned sign, e;
  memcpy(&m, a, 8);
  memcpy(&se, (const char *)a + 8, 2);
  sign = (unsigned)(se & 0x8000);
  e = se & 0x7fff;
  if (e == 0x7fff)
    return sign | ((m << 1) ? inf | 1u << (bits - 1) | (unsigned)(m << 1 >> (64 - bits)) : inf);
  if (m == 0)
    return sign;
  /* the x87 significand has an explicit integer bit: value = m * 2^(e - 16383 - 63), e = 0 is the subnormal scale */
  return half_round(sign, m, (e ? (int)e : 1) - 16383 - 63, bits, bias);
}
unsigned __nfcxx_f16_from_ld(const void *a) { return half_from_ld(a, 10, 15); }
unsigned __nfcxx_bf16_from_ld(const void *a) { return half_from_ld(a, 7, 127); }

#elif __LDBL_MANT_DIG__ == 53
/* long double is a double (Apple arm64): the double conversion, which rounds the exact value once. A quad long double
   (aarch64 Linux) would round twice through double, so it gets no definition here, as before. */
unsigned __nfcxx_f16_from_ld(const void *a)
{
  long double v;
  memcpy(&v, a, sizeof v);
  return __nfcxx_f16_from_f64((double)v);
}
unsigned __nfcxx_bf16_from_ld(const void *a)
{
  long double v;
  memcpy(&v, a, sizeof v);
  return __nfcxx_bf16_from_f64((double)v);
}
#endif

#if defined(__x86_64__)
/* __float128 to binary16: the binary128 bits (the x86-64 and gcc layout) */
static unsigned half_from_f128(const void *a, int bits, int bias)
{
  unsigned inf = 0x7fffu >> bits << bits;
  unsigned long long lo, hi, frac, m;
  unsigned sign, e;
  int e2;
  memcpy(&lo, a, 8);
  memcpy(&hi, (const char *)a + 8, 8);
  sign = (unsigned)(hi >> 63) << 15;
  e = (unsigned)(hi >> 48 & 0x7fff);
  frac = hi & ((1ull << 48) - 1);
  if (e == 0x7fff)
    return sign | ((frac || lo) ? inf | 1u << (bits - 1) | (unsigned)(frac >> (48 - bits)) : inf);
  if (e == 0 && frac == 0 && lo == 0)
    return sign;
  /* the significand is (implicit bit, frac, lo): 113 bits. Its top 62 bits, and a sticky bit for the rest. */
  m = (e ? 1ull << 48 : 0) | frac;
  m = m << 13 | lo >> 51;
  if (lo & ((1ull << 51) - 1))
    m |= 1;
  e2 = (int)(e ? e : 1) - 16383 - 112 + 51;
  return half_round(sign, m, e2, bits, bias);
}
unsigned __nfcxx_f16_from_f128(const void *a) { return half_from_f128(a, 10, 15); }
unsigned __nfcxx_bf16_from_f128(const void *a) { return half_from_f128(a, 7, 127); }

/* Path B (the SSA route, scripts/pathb-ssa-qbe.rb) calls these for a conversion to _Float16 and takes the result as the
   _Float16 of the C convention (class SSE: the low 16 bits of xmm0, the rest ignored). A float return is that register, so
   the binary16 pattern goes in its low bits and no _Float16 support of the C compiler is needed. */
static float f16_in_xmm(unsigned h)
{
  union { float f; unsigned u; } x;
  x.u = h;
  return x.f;
}
float __nfcxx_ld_to_f16(const void *a) { return f16_in_xmm(__nfcxx_f16_from_ld(a)); }
float __nfcxx_f128_to_f16(const void *a) { return f16_in_xmm(__nfcxx_f16_from_f128(a)); }
float __nfcxx_ld_to_bf16(const void *a) { return f16_in_xmm(__nfcxx_bf16_from_ld(a)); }
float __nfcxx_f128_to_bf16(const void *a) { return f16_in_xmm(__nfcxx_bf16_from_f128(a)); }

/* ---- undefined behavior sanitizer (docs/notes/ubsan.md) ---- */

/* 1 when the signed 64-bit product a * b does not fit (the emitter's cmul on a 64-bit type; QBE has no wide product) */
#endif /* defined(__x86_64__) */

/* Helpers of every target (no x87 or _Float128 layout): the overflow test of -fsanitize=signed-integer-overflow and the * failed-check report. Outside the x86-64 block so that aarch64 links them too. */
int __nfcxx_smul64_ovf(s64 a, s64 b)
{
  s64 r;
  return __builtin_mul_overflow(a, b, &r);
}

/* A check of the IR failed at FILE:LINE (-fsanitize=..., the emitter's per-site blocks). KIND is scripts/pathb-qbe-emit.rb's
   UB_KIND. Prints one line in the format of gcc's and clang's runtime ("file:line: runtime error: ...") and aborts, the
   way the silent checks do (SIGABRT). NFCXX_UBSAN_OPTIONS=continue is not offered: the IR has no code after a failed check. */
void __nfcxx_ubsan_report(int kind, const char *file, int line)
{
  static const char *const msg[] = {
    "undefined behavior",                                                         /* 0 trap */
    "signed integer overflow",                                                    /* 1 */
    "division by zero",                                                           /* 2 */
    "shift exponent is negative or not less than the width of the type",          /* 3 */
    "index out of bounds for the array",                                          /* 4 */
    "null pointer dereference or call through a null pointer",                    /* 5 */
    "execution reached an unreachable program point",                             /* 6 */
    "execution reached the end of a value-returning function without returning a value", /* 7 */
    "value is outside the range of representable values of the target integer type",    /* 8 */
    "signed integer overflow: division of the minimum value by -1",               /* 9 */
  };
  if (kind < 0 || kind >= (int)(sizeof msg / sizeof msg[0])) kind = 0;
  fflush(stdout);
  fprintf(stderr, "%s:%d: runtime error: %s\n", file, line, msg[kind]);
  abort();
}

/* SSE2 _mm_pause (the spin-loop hint): the host header declares it inline (gnu_inline), so gcc inlines every call and
   there is no external body; Path B does not inline, and its calls need this definition. */
#if (defined(__x86_64__) || defined(__i386__)) && defined(__ELF__)
void nfcxx_mm_pause(void) { __builtin_ia32_pause(); }
void _mm_pause(void) { nfcxx_mm_pause(); }
/* a C++ caller names the mangled symbol (the header's function is in the C++ namespace, _Z9_mm_pausev) */
__asm__(".globl _Z9_mm_pausev\n.set _Z9_mm_pausev, nfcxx_mm_pause");
#endif

/* __builtin_cpu_init() and __builtin_cpu_supports("feature") (x86; be/nfcxx_ir.c ir_builtin_call): the IR has no libgcc __cpu_model
   to read, so the call goes to these helpers, which ask the host compiler's own built-ins (cpuid through libgcc). The feature
   names are the ones gcc has accepted since version 6 (the argument is a string literal for gcc, a runtime string here); a name
   not listed reads as absent. Where the host is not x86 the answer is always 0. */
#if (defined(__x86_64__) || defined(__i386__)) && defined(__GNUC__) && !defined(__clang__)
void __nfcxx_cpu_init(void) { __builtin_cpu_init(); }
int __nfcxx_cpu_supports(const char *name)
{
#define NFCXX_CPU_FEATURE(f) if (strcmp(name, f) == 0) return __builtin_cpu_supports(f) != 0;
  __builtin_cpu_init();
  NFCXX_CPU_FEATURE("cmov") NFCXX_CPU_FEATURE("mmx") NFCXX_CPU_FEATURE("popcnt") NFCXX_CPU_FEATURE("sse")
  NFCXX_CPU_FEATURE("sse2") NFCXX_CPU_FEATURE("sse3") NFCXX_CPU_FEATURE("ssse3") NFCXX_CPU_FEATURE("sse4.1")
  NFCXX_CPU_FEATURE("sse4.2") NFCXX_CPU_FEATURE("avx") NFCXX_CPU_FEATURE("avx2") NFCXX_CPU_FEATURE("sse4a")
  NFCXX_CPU_FEATURE("fma4") NFCXX_CPU_FEATURE("xop") NFCXX_CPU_FEATURE("fma") NFCXX_CPU_FEATURE("avx512f")
  NFCXX_CPU_FEATURE("bmi") NFCXX_CPU_FEATURE("bmi2") NFCXX_CPU_FEATURE("aes") NFCXX_CPU_FEATURE("pclmul")
  NFCXX_CPU_FEATURE("avx512vl") NFCXX_CPU_FEATURE("avx512bw") NFCXX_CPU_FEATURE("avx512dq") NFCXX_CPU_FEATURE("avx512cd")
#undef NFCXX_CPU_FEATURE
  return 0;
}
#else
void __nfcxx_cpu_init(void) {}
int __nfcxx_cpu_supports(const char *name) { (void)name; return 0; }
#endif

/* The GNU libatomic names Path B's lowering calls (the operations of __atomic_* for sizes 1, 2, 4 and 8) on a Darwin
   host. Darwin's compiler-rt archive has only the outline helpers (__aarch64_ldadd8_relax and the like), so these are
   written here. The builtins in them compile inline for these sizes, so none of them calls back into these names. */
#ifdef __APPLE__
#include <stdint.h>
#define NFCXX_ATOMIC_RMW(N, T)                                                           \
  T __atomic_fetch_add_##N(void *p, T v, int m) { (void)m; return __atomic_fetch_add((T *)p, v, __ATOMIC_SEQ_CST); } \
  T __atomic_fetch_sub_##N(void *p, T v, int m) { (void)m; return __atomic_fetch_sub((T *)p, v, __ATOMIC_SEQ_CST); } \
  T __atomic_fetch_and_##N(void *p, T v, int m) { (void)m; return __atomic_fetch_and((T *)p, v, __ATOMIC_SEQ_CST); } \
  T __atomic_fetch_or_##N(void *p, T v, int m)  { (void)m; return __atomic_fetch_or((T *)p, v, __ATOMIC_SEQ_CST); }  \
  T __atomic_fetch_xor_##N(void *p, T v, int m) { (void)m; return __atomic_fetch_xor((T *)p, v, __ATOMIC_SEQ_CST); } \
  T __atomic_fetch_nand_##N(void *p, T v, int m) { (void)m; return __atomic_fetch_nand((T *)p, v, __ATOMIC_SEQ_CST); } \
  T __atomic_add_fetch_##N(void *p, T v, int m) { (void)m; return __atomic_add_fetch((T *)p, v, __ATOMIC_SEQ_CST); } \
  T __atomic_sub_fetch_##N(void *p, T v, int m) { (void)m; return __atomic_sub_fetch((T *)p, v, __ATOMIC_SEQ_CST); } \
  T __atomic_and_fetch_##N(void *p, T v, int m) { (void)m; return __atomic_and_fetch((T *)p, v, __ATOMIC_SEQ_CST); } \
  T __atomic_or_fetch_##N(void *p, T v, int m)  { (void)m; return __atomic_or_fetch((T *)p, v, __ATOMIC_SEQ_CST); }  \
  T __atomic_xor_fetch_##N(void *p, T v, int m) { (void)m; return __atomic_xor_fetch((T *)p, v, __ATOMIC_SEQ_CST); } \
  T __atomic_nand_fetch_##N(void *p, T v, int m) { (void)m; return __atomic_nand_fetch((T *)p, v, __ATOMIC_SEQ_CST); } \
  T __atomic_exchange_##N(void *p, T v, int m) { (void)m; return __atomic_exchange_n((T *)p, v, __ATOMIC_SEQ_CST); } \
  void __atomic_store_##N(void *p, T v, int m) { (void)m; __atomic_store_n((T *)p, v, __ATOMIC_SEQ_CST); }            \
  T __atomic_load_##N(void *p, int m) { (void)m; return __atomic_load_n((T *)p, __ATOMIC_SEQ_CST); }                  \
  _Bool __atomic_compare_exchange_##N(void *p, void *e, T d, int weak, int s, int f) {                                 \
    (void)weak; (void)s; (void)f;                                                                                        \
    return __atomic_compare_exchange_n((T *)p, (T *)e, d, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);                       \
  }
NFCXX_ATOMIC_RMW(1, uint8_t)
NFCXX_ATOMIC_RMW(2, uint16_t)
NFCXX_ATOMIC_RMW(4, uint32_t)
NFCXX_ATOMIC_RMW(8, uint64_t)
#endif

#if defined(_WIN32)
/* glibc's classification functions, which the front end calls for the built-ins on a long double (be/nfcxx_ir.c): MinGW-w64's
   C library has only __isnanl and __signbitl of them. */
int __isinfl(long double x) { return __builtin_isinf_sign(x); }
int __finitel(long double x) { return __builtin_isfinite(x); }
#endif

/* ---- trampolines: the address of a nested C function that uses variables of the function around it (docs/notes/pathb-nested.md) ----

   env is the function's environment, in the frame of the function around it, and starts with 48 bytes for this code: load env into
   the register of QBE's `env` parameter (rax; x9 on AArch64) and jump to fn. The page is made executable, as gcc's libgcc does for the
   same purpose. The code that is there already is left as it is: another thread can be running it. */
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
void *__nfcxx_trampoline(void *env, void *fn) {
#if defined(__x86_64__)
  unsigned char code[23] = {0x49, 0xbb, 0, 0, 0, 0, 0, 0, 0, 0, 0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0x41, 0xff, 0xe3};
  memcpy(code + 2, &fn, 8);          /* movabs $fn, %r11; movabs $env, %rax; jmp *%r11 */
  memcpy(code + 12, &env, 8);
#else
  uint32_t code[8] = {0x58000089, 0x580000b0, 0xd61f0200, 0xd503201f};
  memcpy(code + 4, &env, 8);         /* ldr x9, env; ldr x16, fn; br x16; nop; env; fn */
  memcpy(code + 6, &fn, 8);
#endif
  if (memcmp(env, code, sizeof code) != 0) {
    uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE), from = (uintptr_t)env & -page;
    if (mprotect((void *)from, (uintptr_t)env + sizeof code - from, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) abort();
    memcpy(env, code, sizeof code);
    __builtin___clear_cache((char *)env, (char *)env + sizeof code);
  }
  return env;
}
#endif
