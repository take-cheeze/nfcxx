// Device builtins that the tables of tables.inc do not have, or have in a form that drops an argument (the shuffles'
// and votes' masks and widths). X(names, text): the text is emitted once when the unit needs one of the names; an entry
// here replaces a tables.inc entry of its name. Edit this file by hand.
{"__shfl_xor_sync", R"NFCXX(extern "C" int __nfcxx_shfl_xor_sync_i(unsigned, int, int);
extern "C" float __nfcxx_shfl_xor_sync_f(unsigned, float, int);
extern "C" int __nfcxx_shfl_xor_sync_w(unsigned, int, int, unsigned);
static inline int __shfl_xor_sync(unsigned m, int v, int l) { return __nfcxx_shfl_xor_sync_i(m, v, l); }
static inline unsigned __shfl_xor_sync(unsigned m, unsigned v, int l) { return (unsigned)__nfcxx_shfl_xor_sync_i(m, (int)v, l); }
static inline float __shfl_xor_sync(unsigned m, float v, int l) { return __nfcxx_shfl_xor_sync_f(m, v, l); }
static inline int __shfl_xor_sync(unsigned m, int v, int l, int w) { return __nfcxx_shfl_xor_sync_w(m, v, l, ((32u - (unsigned)w) << 8) | ((unsigned)w - 1u)); }
static inline unsigned __shfl_xor_sync(unsigned m, unsigned v, int l, int w) { return (unsigned)__nfcxx_shfl_xor_sync_w(m, (int)v, l, ((32u - (unsigned)w) << 8) | ((unsigned)w - 1u)); }
static inline float __shfl_xor_sync(unsigned m, float v, int l, int w) { return __nfcxx_bits_float((unsigned)__nfcxx_shfl_xor_sync_w(m, (int)__nfcxx_float_bits(v), l, ((32u - (unsigned)w) << 8) | ((unsigned)w - 1u))); }
static inline unsigned long long __shfl_xor_sync(unsigned m, unsigned long long v, int l) { unsigned a = __shfl_xor_sync(m, (unsigned)v, l); unsigned b = __shfl_xor_sync(m, (unsigned)(v >> 32), l); return ((unsigned long long)b << 32) | a; }
static inline long long __shfl_xor_sync(unsigned m, long long v, int l) { return (long long)__shfl_xor_sync(m, (unsigned long long)v, l); }
static inline unsigned long __shfl_xor_sync(unsigned m, unsigned long v, int l) { return (unsigned long)__shfl_xor_sync(m, (unsigned long long)v, l); }
static inline long __shfl_xor_sync(unsigned m, long v, int l) { return (long)__shfl_xor_sync(m, (unsigned long long)v, l); }
)NFCXX"},
{"__shfl_down_sync", R"NFCXX(extern "C" int __nfcxx_shfl_down_sync_i(unsigned, int, int);
extern "C" float __nfcxx_shfl_down_sync_f(unsigned, float, int);
extern "C" int __nfcxx_shfl_down_sync_w(unsigned, int, int, unsigned);
static inline int __shfl_down_sync(unsigned m, int v, int l) { return __nfcxx_shfl_down_sync_i(m, v, l); }
static inline unsigned __shfl_down_sync(unsigned m, unsigned v, int l) { return (unsigned)__nfcxx_shfl_down_sync_i(m, (int)v, l); }
static inline float __shfl_down_sync(unsigned m, float v, int l) { return __nfcxx_shfl_down_sync_f(m, v, l); }
static inline int __shfl_down_sync(unsigned m, int v, int l, int w) { return __nfcxx_shfl_down_sync_w(m, v, l, ((32u - (unsigned)w) << 8) | ((unsigned)w - 1u)); }
static inline unsigned __shfl_down_sync(unsigned m, unsigned v, int l, int w) { return (unsigned)__nfcxx_shfl_down_sync_w(m, (int)v, l, ((32u - (unsigned)w) << 8) | ((unsigned)w - 1u)); }
static inline float __shfl_down_sync(unsigned m, float v, int l, int w) { return __nfcxx_bits_float((unsigned)__nfcxx_shfl_down_sync_w(m, (int)__nfcxx_float_bits(v), l, ((32u - (unsigned)w) << 8) | ((unsigned)w - 1u))); }
static inline unsigned long long __shfl_down_sync(unsigned m, unsigned long long v, int l) { unsigned a = __shfl_down_sync(m, (unsigned)v, l); unsigned b = __shfl_down_sync(m, (unsigned)(v >> 32), l); return ((unsigned long long)b << 32) | a; }
static inline long long __shfl_down_sync(unsigned m, long long v, int l) { return (long long)__shfl_down_sync(m, (unsigned long long)v, l); }
static inline unsigned long __shfl_down_sync(unsigned m, unsigned long v, int l) { return (unsigned long)__shfl_down_sync(m, (unsigned long long)v, l); }
static inline long __shfl_down_sync(unsigned m, long v, int l) { return (long)__shfl_down_sync(m, (unsigned long long)v, l); }
)NFCXX"},
{"__shfl_up_sync", R"NFCXX(extern "C" int __nfcxx_shfl_up_sync_i(unsigned, int, int);
extern "C" float __nfcxx_shfl_up_sync_f(unsigned, float, int);
extern "C" int __nfcxx_shfl_up_sync_w(unsigned, int, int, unsigned);
static inline int __shfl_up_sync(unsigned m, int v, int l) { return __nfcxx_shfl_up_sync_i(m, v, l); }
static inline unsigned __shfl_up_sync(unsigned m, unsigned v, int l) { return (unsigned)__nfcxx_shfl_up_sync_i(m, (int)v, l); }
static inline float __shfl_up_sync(unsigned m, float v, int l) { return __nfcxx_shfl_up_sync_f(m, v, l); }
static inline int __shfl_up_sync(unsigned m, int v, int l, int w) { return __nfcxx_shfl_up_sync_w(m, v, l, ((32u - (unsigned)w) << 8)); }
static inline unsigned __shfl_up_sync(unsigned m, unsigned v, int l, int w) { return (unsigned)__nfcxx_shfl_up_sync_w(m, (int)v, l, ((32u - (unsigned)w) << 8)); }
static inline float __shfl_up_sync(unsigned m, float v, int l, int w) { return __nfcxx_bits_float((unsigned)__nfcxx_shfl_up_sync_w(m, (int)__nfcxx_float_bits(v), l, ((32u - (unsigned)w) << 8))); }
static inline unsigned long long __shfl_up_sync(unsigned m, unsigned long long v, int l) { unsigned a = __shfl_up_sync(m, (unsigned)v, l); unsigned b = __shfl_up_sync(m, (unsigned)(v >> 32), l); return ((unsigned long long)b << 32) | a; }
static inline long long __shfl_up_sync(unsigned m, long long v, int l) { return (long long)__shfl_up_sync(m, (unsigned long long)v, l); }
static inline unsigned long __shfl_up_sync(unsigned m, unsigned long v, int l) { return (unsigned long)__shfl_up_sync(m, (unsigned long long)v, l); }
static inline long __shfl_up_sync(unsigned m, long v, int l) { return (long)__shfl_up_sync(m, (unsigned long long)v, l); }
)NFCXX"},
{"__shfl_sync", R"NFCXX(extern "C" int __nfcxx_shfl_sync_i(unsigned, int, int);
extern "C" float __nfcxx_shfl_sync_f(unsigned, float, int);
extern "C" int __nfcxx_shfl_sync_w(unsigned, int, int, unsigned);
static inline int __shfl_sync(unsigned m, int v, int l) { return __nfcxx_shfl_sync_i(m, v, l); }
static inline unsigned __shfl_sync(unsigned m, unsigned v, int l) { return (unsigned)__nfcxx_shfl_sync_i(m, (int)v, l); }
static inline float __shfl_sync(unsigned m, float v, int l) { return __nfcxx_shfl_sync_f(m, v, l); }
static inline int __shfl_sync(unsigned m, int v, int l, int w) { return __nfcxx_shfl_sync_w(m, v, l, ((32u - (unsigned)w) << 8) | ((unsigned)w - 1u)); }
static inline unsigned __shfl_sync(unsigned m, unsigned v, int l, int w) { return (unsigned)__nfcxx_shfl_sync_w(m, (int)v, l, ((32u - (unsigned)w) << 8) | ((unsigned)w - 1u)); }
static inline float __shfl_sync(unsigned m, float v, int l, int w) { return __nfcxx_bits_float((unsigned)__nfcxx_shfl_sync_w(m, (int)__nfcxx_float_bits(v), l, ((32u - (unsigned)w) << 8) | ((unsigned)w - 1u))); }
static inline unsigned long long __shfl_sync(unsigned m, unsigned long long v, int l) { unsigned a = __shfl_sync(m, (unsigned)v, l); unsigned b = __shfl_sync(m, (unsigned)(v >> 32), l); return ((unsigned long long)b << 32) | a; }
static inline long long __shfl_sync(unsigned m, long long v, int l) { return (long long)__shfl_sync(m, (unsigned long long)v, l); }
static inline unsigned long __shfl_sync(unsigned m, unsigned long v, int l) { return (unsigned long)__shfl_sync(m, (unsigned long long)v, l); }
static inline long __shfl_sync(unsigned m, long v, int l) { return (long)__shfl_sync(m, (unsigned long long)v, l); }
)NFCXX"},
{"__ballot_sync", R"NFCXX(extern "C" unsigned __nfcxx_ballot_sync(unsigned, int);
static inline unsigned __ballot_sync(unsigned m, int p) { return __nfcxx_ballot_sync(m, p); }
)NFCXX"},
{"__any_sync", R"NFCXX(extern "C" int __nfcxx_any_sync(unsigned, int);
static inline int __any_sync(unsigned m, int p) { return __nfcxx_any_sync(m, p); }
)NFCXX"},
{"__all_sync", R"NFCXX(extern "C" int __nfcxx_all_sync(unsigned, int);
static inline int __all_sync(unsigned m, int p) { return __nfcxx_all_sync(m, p); }
)NFCXX"},
{"__match_any_sync", R"NFCXX(extern "C" unsigned __nfcxx_match_any_sync(unsigned, unsigned);
static inline unsigned __match_any_sync(unsigned m, unsigned v) { return __nfcxx_match_any_sync(m, v); }
static inline unsigned __match_any_sync(unsigned m, int v) { return __nfcxx_match_any_sync(m, (unsigned)v); }
static inline unsigned __match_any_sync(unsigned m, float v) { return __nfcxx_match_any_sync(m, __nfcxx_float_bits(v)); }
)NFCXX"},
{"__reduce_add_sync", R"NFCXX(extern "C" unsigned __nfcxx_reduce_add_sync(unsigned, unsigned);
static inline unsigned __reduce_add_sync(unsigned m, unsigned v) { return __nfcxx_reduce_add_sync(m, v); }
)NFCXX"},
{"__reduce_min_sync", R"NFCXX(extern "C" int __nfcxx_reduce_min_sync_s(unsigned, int);
extern "C" unsigned __nfcxx_reduce_min_sync_u(unsigned, unsigned);
static inline int __reduce_min_sync(unsigned m, int v) { return __nfcxx_reduce_min_sync_s(m, v); }
static inline unsigned __reduce_min_sync(unsigned m, unsigned v) { return __nfcxx_reduce_min_sync_u(m, v); }
)NFCXX"},
{"__reduce_max_sync", R"NFCXX(extern "C" int __nfcxx_reduce_max_sync_s(unsigned, int);
extern "C" unsigned __nfcxx_reduce_max_sync_u(unsigned, unsigned);
static inline int __reduce_max_sync(unsigned m, int v) { return __nfcxx_reduce_max_sync_s(m, v); }
static inline unsigned __reduce_max_sync(unsigned m, unsigned v) { return __nfcxx_reduce_max_sync_u(m, v); }
)NFCXX"},
{"__syncthreads_and", R"NFCXX(extern "C" int __nfcxx_syncthreads_and(int);
static inline int __syncthreads_and(int p) { return __nfcxx_syncthreads_and(p); }
)NFCXX"},
{"__syncthreads_count", R"NFCXX(extern "C" int __nfcxx_syncthreads_count(int);
static inline int __syncthreads_count(int p) { return __nfcxx_syncthreads_count(p); }
)NFCXX"},
{"__threadfence", R"NFCXX(extern "C" void __nfcxx_threadfence(void);
static inline void __threadfence(void) { __nfcxx_threadfence(); }
)NFCXX"},
{"__threadfence_block", R"NFCXX(extern "C" void __nfcxx_threadfence_block(void);
static inline void __threadfence_block(void) { __nfcxx_threadfence_block(); }
)NFCXX"},
{"__fmul_rn", R"NFCXX(extern "C" float __nfcxx_fmul_rn(float, float);
static inline float __fmul_rn(float a, float b) { return __nfcxx_fmul_rn(a, b); }
)NFCXX"},
{"__fadd_rn", R"NFCXX(extern "C" float __nfcxx_fadd_rn(float, float);
static inline float __fadd_rn(float a, float b) { return __nfcxx_fadd_rn(a, b); }
)NFCXX"},
{"__fsub_rn", R"NFCXX(extern "C" float __nfcxx_fsub_rn(float, float);
static inline float __fsub_rn(float a, float b) { return __nfcxx_fsub_rn(a, b); }
)NFCXX"},
{"__fdiv_rn", R"NFCXX(extern "C" float __nfcxx_fdiv_rn(float, float);
static inline float __fdiv_rn(float a, float b) { return __nfcxx_fdiv_rn(a, b); }
)NFCXX"},
{"__fmaf_rn", R"NFCXX(extern "C" float __nfcxx_ffma_rn(float, float, float);
static inline float __fmaf_rn(float a, float b, float c) { return __nfcxx_ffma_rn(a, b, c); }
)NFCXX"},
{"__fmaf_rd", R"NFCXX(extern "C" float __nfcxx_ffma_rm(float, float, float);
static inline float __fmaf_rd(float a, float b, float c) { return __nfcxx_ffma_rm(a, b, c); }
)NFCXX"},
{"__fsub_rd", R"NFCXX(extern "C" float __nfcxx_fsub_rm(float, float);
static inline float __fsub_rd(float a, float b) { return __nfcxx_fsub_rm(a, b); }
)NFCXX"},
{"__fadd_rd", R"NFCXX(extern "C" float __nfcxx_fadd_rm(float, float);
static inline float __fadd_rd(float a, float b) { return __nfcxx_fadd_rm(a, b); }
)NFCXX"},
{"__fadd_ru", R"NFCXX(extern "C" float __nfcxx_fadd_rp(float, float);
static inline float __fadd_ru(float a, float b) { return __nfcxx_fadd_rp(a, b); }
)NFCXX"},
{"__fsub_ru", R"NFCXX(extern "C" float __nfcxx_fsub_rp(float, float);
static inline float __fsub_ru(float a, float b) { return __nfcxx_fsub_rp(a, b); }
)NFCXX"},
{"__fsqrt_rn", R"NFCXX(extern "C" float __nfcxx_fsqrt_rn(float);
static inline float __fsqrt_rn(float a) { return __nfcxx_fsqrt_rn(a); }
)NFCXX"},
{"__fsqrt_ru", R"NFCXX(extern "C" float __nfcxx_fsqrt_rp(float);
static inline float __fsqrt_ru(float a) { return __nfcxx_fsqrt_rp(a); }
)NFCXX"},
{"__fsqrt_rd", R"NFCXX(extern "C" float __nfcxx_fsqrt_rm(float);
static inline float __fsqrt_rd(float a) { return __nfcxx_fsqrt_rm(a); }
)NFCXX"},
{"__uint_as_float", R"NFCXX(static inline float __uint_as_float(unsigned u) { return __nfcxx_bits_float(u); }
)NFCXX"},
{"__int_as_float", R"NFCXX(static inline float __int_as_float(int i) { return __nfcxx_bits_float((unsigned)i); }
)NFCXX"},
{"__float_as_int", R"NFCXX(static inline int __float_as_int(float f) { return (int)__nfcxx_float_bits(f); }
)NFCXX"},
{"__float2int_rz", R"NFCXX(static inline int __float2int_rz(float f) { return (int)f; }
)NFCXX"},
{"__float2uint_rz", R"NFCXX(static inline unsigned __float2uint_rz(float f) { return (unsigned)f; }
)NFCXX"},
{"__float2ll_rz", R"NFCXX(static inline long long __float2ll_rz(float f) { return (long long)f; }
)NFCXX"},
{"__float2uint_rd", R"NFCXX(extern "C" int __nfcxx_rmi_u32(float);
static inline unsigned __float2uint_rd(float f) { return (unsigned)__nfcxx_rmi_u32(f); }
)NFCXX"},
{"__clz", R"NFCXX(extern "C" unsigned __nfcxx_clz(unsigned);
static inline int __clz(int x) { return (int)__nfcxx_clz((unsigned)x); }
)NFCXX"},
{"__ffs", R"NFCXX(extern "C" unsigned __nfcxx_brev(unsigned);
extern "C" unsigned __nfcxx_bfind_shiftamt(unsigned);
// bfind.shiftamt of 0 is 0xffffffff, so __ffs(0) is 0
static inline int __ffs(int x) { return (int)(__nfcxx_bfind_shiftamt(__nfcxx_brev((unsigned)x)) + 1u); }
)NFCXX"},
{"__clzll", R"NFCXX(extern "C" unsigned __nfcxx_clz(unsigned);
static inline int __clzll(long long x) {
  unsigned hi = (unsigned)((unsigned long long)x >> 32);
  return hi ? (int)__nfcxx_clz(hi) : 32 + (int)__nfcxx_clz((unsigned)x);
}
)NFCXX"},
{"__ffsll", R"NFCXX(extern "C" unsigned __nfcxx_brev(unsigned);
extern "C" unsigned __nfcxx_bfind_shiftamt(unsigned);
static inline int __ffsll(long long x) {
  unsigned lo = (unsigned)x, hi = (unsigned)((unsigned long long)x >> 32);
  if (lo) return (int)__nfcxx_bfind_shiftamt(__nfcxx_brev(lo)) + 1;
  return hi ? (int)__nfcxx_bfind_shiftamt(__nfcxx_brev(hi)) + 33 : 0;
}
)NFCXX"},
{"__funnelshift_r", R"NFCXX(static inline unsigned __funnelshift_r(unsigned lo, unsigned hi, unsigned s) {
  return (unsigned)((((unsigned long long)hi << 32) | lo) >> (s & 31u));
}
)NFCXX"},
{"__funnelshift_l", R"NFCXX(static inline unsigned __funnelshift_l(unsigned lo, unsigned hi, unsigned s) {
  return (unsigned)(((((unsigned long long)hi << 32) | lo) << (s & 31u)) >> 32);
}
)NFCXX"},
{"clock64", R"NFCXX(extern "C" long long __nfcxx_clock64(void);
static inline long long clock64(void) { return __nfcxx_clock64(); }
)NFCXX"},
{"ldexp", R"NFCXX(static inline double __nfcxx_two_to(int e) {
  union { unsigned long long u; double d; } v;
  v.u = (unsigned long long)(1023 + e) << 52;
  return v.d;
}
static inline double ldexp(double x, int n) {
  if (n > 1023) {
    x *= __nfcxx_two_to(1023); n -= 1023;
    if (n > 1023) { x *= __nfcxx_two_to(1023); n -= 1023; if (n > 1023) n = 1023; }
  } else if (n < -1022) {
    // 2^-969 = 2^-1022 * 2^53: the last factor rounds once into the subnormals
    x *= __nfcxx_two_to(-969); n += 969;
    if (n < -1022) { x *= __nfcxx_two_to(-969); n += 969; if (n < -1022) n = -1022; }
  }
  return x * __nfcxx_two_to(n);
}
)NFCXX"},
{"pow", R"NFCXX(#ifndef __NFCXX_DPOW
#define __NFCXX_DPOW
// double pow in double-double arithmetic (+ - * / and the bits only). A whole exponent up to 4096 is a product of
// squares, rounded once (10^22 and the like are exact); any other is exp(y log x) with log x to about 70 bits.
union __nfcxx_dbits { double d; unsigned long long u; };
static inline unsigned long long __nfcxx_d2u(double x) { __nfcxx_dbits b; b.d = x; return b.u; }
static inline double __nfcxx_u2d(unsigned long long u) { __nfcxx_dbits b; b.u = u; return b.d; }
static inline double __nfcxx_dp2(int n) { return __nfcxx_u2d((unsigned long long)(n + 1023) << 52); }
struct __nfcxx_dd { double hi, lo; };
static inline __nfcxx_dd __nfcxx_mkdd(double hi, double lo) { __nfcxx_dd r; r.hi = hi; r.lo = lo; return r; }
// the last bit cleared: an integer operation between a sum and its compensation term, so that nothing downstream
// simplifies the pair algebraically or fuses it
static inline double __nfcxx_blunt(double x) { return __nfcxx_u2d(__nfcxx_d2u(x) & ~1ULL); }
static inline __nfcxx_dd __nfcxx_two_sum(double a, double b) {
  const double s = __nfcxx_blunt(a + b), v = s - a;
  return __nfcxx_mkdd(s, (a - (s - v)) + (b - v));
}
static inline __nfcxx_dd __nfcxx_two_prod(double a, double b) {
  const double ah = __nfcxx_u2d(__nfcxx_d2u(a) & 0xfffffffff8000000ULL), al = a - ah;
  const double bh = __nfcxx_u2d(__nfcxx_d2u(b) & 0xfffffffff8000000ULL), bl = b - bh;
  const double p = __nfcxx_blunt(a * b);
  return __nfcxx_mkdd(p, ((ah * bh - p) + ah * bl + al * bh) + al * bl);
}
static inline __nfcxx_dd __nfcxx_dd_mul(__nfcxx_dd a, __nfcxx_dd b) {
  const __nfcxx_dd p = __nfcxx_two_prod(a.hi, b.hi);
  return __nfcxx_two_sum(p.hi, p.lo + (a.hi * b.lo + a.lo * b.hi));
}
// exp(h + l)
static inline double __nfcxx_dexp2part(double h, double l) {
  if (h > 710.0) return __nfcxx_u2d(0x7ff0000000000000ULL);
  if (h < -746.0) return 0.0;
  const double v = h * 1.44269504088896338700;
  const int k = (int)(v < 0.0 ? v - 0.5 : v + 0.5);
  const double r = (h - k * 6.93147180369123816490e-01) - (k * 1.90821492927058770002e-10 - l);
  const double p = 1.0 / 2 + r * (1.0 / 6 + r * (1.0 / 24 + r * (1.0 / 120 + r * (1.0 / 720 + r * (1.0 / 5040 +
                   r * (1.0 / 40320 + r * (1.0 / 362880 + r * (1.0 / 3628800 + r * (1.0 / 39916800 +
                   r * (1.0 / 479001600 + r * (1.0 / 6227020800.0)))))))))));
  const double y = 1.0 + (r + r * r * p);
  if (k > 1023) return y * __nfcxx_dp2(1023) * __nfcxx_dp2(k - 1023);
  if (k < -1022) return y * __nfcxx_dp2(k + 54) * __nfcxx_dp2(-54);
  return y * __nfcxx_dp2(k);
}
// log(x), x > 0 and finite
static inline __nfcxx_dd __nfcxx_dlog_dd(double x) {
  int k = 0;
  if (x < 2.2250738585072014e-308) { x *= 18014398509481984.0; k = -54; }
  const unsigned long long u = __nfcxx_d2u(x);
  k += (int)(u >> 52) - 1023;
  double m = __nfcxx_u2d((u & 0x000fffffffffffffULL) | 0x3ff0000000000000ULL);
  if (m > 1.41421356237309514547) { m *= 0.5; k++; }
  const double f = m - 1.0;
  const __nfcxx_dd d = __nfcxx_two_sum(m, 1.0);
  const double sh = f / d.hi;
  const __nfcxx_dd q = __nfcxx_two_prod(sh, d.hi);
  const double sl = (((f - q.hi) - q.lo) - sh * d.lo) / d.hi;
  const __nfcxx_dd zz = __nfcxx_two_prod(sh, sh);
  const double zh = zz.hi, zl = zz.lo + 2.0 * sh * sl;
  __nfcxx_dd t = __nfcxx_two_prod(zh, 0.333333333333333314830);
  const double tail = zh * zh * (1.0 / 5 + zh * (1.0 / 7 + zh * (1.0 / 9 + zh * (1.0 / 11 + zh * (1.0 / 13 +
                      zh * (1.0 / 15 + zh * (1.0 / 17 + zh * (1.0 / 19 + zh * (1.0 / 21 + zh * (1.0 / 23))))))))));
  t = __nfcxx_two_sum(t.hi, t.lo + zh * 1.85037170770859413132e-17 + zl * 0.333333333333333314830 + tail);
  const __nfcxx_dd st = __nfcxx_two_prod(sh, t.hi);
  const __nfcxx_dd h = __nfcxx_two_sum(2.0 * sh, 2.0 * st.hi);
  const double l = h.lo + 2.0 * (st.lo + sh * t.lo + sl * t.hi + sl);
  const __nfcxx_dd s = __nfcxx_two_sum(k * 6.93147180369123816490e-01, h.hi);
  return __nfcxx_two_sum(s.hi, s.lo + l + k * 1.90821492927058770002e-10);
}
static inline double pow(double x, double y) {
  const double inf = __nfcxx_u2d(0x7ff0000000000000ULL);
  if (y == 0.0 || x == 1.0) return 1.0;
  if (x != x || y != y) return x + y;
  const double ax = __nfcxx_u2d(__nfcxx_d2u(x) & 0x7fffffffffffffffULL);
  const double ay = __nfcxx_u2d(__nfcxx_d2u(y) & 0x7fffffffffffffffULL);
  if (ay == inf) return ax == 1.0 ? 1.0 : (ax > 1.0) == (y > 0.0) ? inf : 0.0;
  // is y an integer, and an odd one? From 2^53 up every double is an even integer.
  bool whole = ay >= 9007199254740992.0, odd = false;
  long long n = 0;
  if (!whole) {
    n = (long long)ay;
    whole = (double)n == ay;
    odd = whole && (n & 1);
  }
  const bool negative = (__nfcxx_d2u(x) >> 63) != 0 && odd;
  if (ax == 0.0 || ax == inf) {
    const double r = (ax == 0.0) == (y < 0.0) ? inf : 0.0;
    return negative ? -r : r;
  }
  if (x < 0.0 && !whole) return __nfcxx_u2d(0x7ff8000000000000ULL);
  if (whole && n >= 1 && n <= 4096) {
    __nfcxx_dd r = __nfcxx_mkdd(1.0, 0.0), b = __nfcxx_mkdd(ax, 0.0);
    for (long long e = n;;) {
      if (e & 1) r = __nfcxx_dd_mul(r, b);
      e >>= 1;
      if (!e) break;
      b = __nfcxx_dd_mul(b, b);
    }
    // in range, with the low part still a whole double-double (not lost under the subnormals)
    if (r.hi < 8.0e307 && r.hi > 1.0e-280) {
      double v = r.hi + r.lo;   // one rounding
      if (y < 0.0) {
        // scaled down first: the quotient of a large power would have its low half under the subnormals
        const double sc = r.hi > 1.0e150 ? __nfcxx_dp2(-600) : 1.0, rh = r.hi * sc, rl = r.lo * sc;
        const double q = 1.0 / rh;
        const __nfcxx_dd t = __nfcxx_two_prod(q, rh);
        v = (q + (((1.0 - t.hi) - t.lo) - q * rl) / rh) * sc;
      }
      return negative ? -v : v;
    }
  }
  const __nfcxx_dd l = __nfcxx_dlog_dd(ax);
  const double rough = y * l.hi;
  double r;
  if (rough > 710.0) r = inf;
  else if (rough < -746.0) r = 0.0;
  else {
    const __nfcxx_dd p = __nfcxx_two_prod(y, l.hi);
    const __nfcxx_dd s = __nfcxx_two_sum(p.hi, p.lo + y * l.lo);
    r = __nfcxx_dexp2part(s.hi, s.lo);
  }
  return negative ? -r : r;
}
static inline double pow(double x, int y) { return pow(x, (double)y); }
#endif
)NFCXX"},
{"atomicSub", R"NFCXX(extern "C" int __nfcxx_atomic_add_i(int *, int);
static inline int atomicSub(int *p, int v) { return __nfcxx_atomic_add_i(p, (int)(0u - (unsigned)v)); }
static inline unsigned atomicSub(unsigned *p, unsigned v) { return (unsigned)__nfcxx_atomic_add_i((int *)p, (int)(0u - v)); }
)NFCXX"},
{"ulonglong2 make_ulonglong2", R"NFCXX(#ifndef __NFCXX_ULONGLONG2
#define __NFCXX_ULONGLONG2
struct __align__(16) ulonglong2 { unsigned long long x, y; };
static inline ulonglong2 make_ulonglong2(unsigned long long x, unsigned long long y) { ulonglong2 r = {x, y}; return r; }
#endif
)NFCXX"},
{"__sincosf", R"NFCXX(static inline void __sincosf(float x, float *s, float *c) { *s = sinf(x); *c = cosf(x); }
)NFCXX"},
{"atomicMin", R"NFCXX(extern "C" int __nfcxx_atomic_min_i(int *, int);
extern "C" int __nfcxx_atomic_umin_i(int *, int);
static inline int atomicMin(int *p, int v) { return __nfcxx_atomic_min_i(p, v); }
static inline unsigned atomicMin(unsigned *p, unsigned v) { return (unsigned)__nfcxx_atomic_umin_i((int *)p, (int)v); }
extern "C" long long __nfcxx_atomic_umin_l(long long *, long long);
static inline unsigned long long atomicMin(unsigned long long *p, unsigned long long v) { return (unsigned long long)__nfcxx_atomic_umin_l((long long *)p, (long long)v); }
static inline unsigned long atomicMin(unsigned long *p, unsigned long v) { return (unsigned long)__nfcxx_atomic_umin_l((long long *)p, (long long)v); }
)NFCXX"},
{"atomicMax", R"NFCXX(extern "C" int __nfcxx_atomic_max_i(int *, int);
extern "C" int __nfcxx_atomic_umax_i(int *, int);
static inline int atomicMax(int *p, int v) { return __nfcxx_atomic_max_i(p, v); }
static inline unsigned atomicMax(unsigned *p, unsigned v) { return (unsigned)__nfcxx_atomic_umax_i((int *)p, (int)v); }
extern "C" long long __nfcxx_atomic_umax_l(long long *, long long);
static inline unsigned long long atomicMax(unsigned long long *p, unsigned long long v) { return (unsigned long long)__nfcxx_atomic_umax_l((long long *)p, (long long)v); }
static inline unsigned long atomicMax(unsigned long *p, unsigned long v) { return (unsigned long)__nfcxx_atomic_umax_l((long long *)p, (long long)v); }
)NFCXX"},
{"atomicOr", R"NFCXX(extern "C" int __nfcxx_atomic_or_i(int *, int);
static inline int atomicOr(int *p, int v) { return __nfcxx_atomic_or_i(p, v); }
static inline unsigned atomicOr(unsigned *p, unsigned v) { return (unsigned)__nfcxx_atomic_or_i((int *)p, (int)v); }
extern "C" long long __nfcxx_atomic_or_l(long long *, long long);
static inline unsigned long long atomicOr(unsigned long long *p, unsigned long long v) { return (unsigned long long)__nfcxx_atomic_or_l((long long *)p, (long long)v); }
static inline unsigned long atomicOr(unsigned long *p, unsigned long v) { return (unsigned long)__nfcxx_atomic_or_l((long long *)p, (long long)v); }
)NFCXX"},
{"atomicAnd", R"NFCXX(extern "C" int __nfcxx_atomic_and_i(int *, int);
static inline int atomicAnd(int *p, int v) { return __nfcxx_atomic_and_i(p, v); }
static inline unsigned atomicAnd(unsigned *p, unsigned v) { return (unsigned)__nfcxx_atomic_and_i((int *)p, (int)v); }
extern "C" long long __nfcxx_atomic_and_l(long long *, long long);
static inline unsigned long long atomicAnd(unsigned long long *p, unsigned long long v) { return (unsigned long long)__nfcxx_atomic_and_l((long long *)p, (long long)v); }
static inline unsigned long atomicAnd(unsigned long *p, unsigned long v) { return (unsigned long)__nfcxx_atomic_and_l((long long *)p, (long long)v); }
)NFCXX"},
{"atomicCAS", R"NFCXX(extern "C" int __nfcxx_atomic_cas_i(int *, int, int);
static inline int atomicCAS(int *p, int c, int v) { return __nfcxx_atomic_cas_i(p, c, v); }
static inline unsigned atomicCAS(unsigned *p, unsigned c, unsigned v) { return (unsigned)__nfcxx_atomic_cas_i((int *)p, (int)c, (int)v); }
extern "C" long long __nfcxx_atomic_cas_l(long long *, long long, long long);
static inline long long atomicCAS(long long *p, long long c, long long v) { return __nfcxx_atomic_cas_l(p, c, v); }
static inline unsigned long long atomicCAS(unsigned long long *p, unsigned long long c, unsigned long long v) { return (unsigned long long)__nfcxx_atomic_cas_l((long long *)p, (long long)c, (long long)v); }
static inline unsigned long atomicCAS(unsigned long *p, unsigned long c, unsigned long v) { return (unsigned long)__nfcxx_atomic_cas_l((long long *)p, (long long)c, (long long)v); }
)NFCXX"},
{"__ldg", R"NFCXX(static inline float __ldg(const float *p) { return *p; }
static inline int __ldg(const int *p) { return *p; }
static inline unsigned __ldg(const unsigned *p) { return *p; }
template <typename T> static inline T __ldg(const T *p) { return *p; }
)NFCXX"},
{"__ldcg", R"NFCXX(// ld.cg: the value of the L2 cache (another block's writes are seen); 16 bytes are read by one instruction
template <typename T> static inline T __ldcg(const T *p) {
  static_assert(sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8 || sizeof(T) == 16, "__ldcg: size not lowered");
  union __nfcxx_u { unsigned w[sizeof(T) < 4 ? 1 : sizeof(T) / 4]; unsigned short h; T v; __nfcxx_u() {} } u;
  if constexpr (sizeof(T) == 2) {
    unsigned short a; asm volatile("ld.cg.u16 %0, [%1];" : "=h"(a) : "l"(p)); u.h = a;
  } else if constexpr (sizeof(T) == 4) {
    unsigned a; asm volatile("ld.cg.u32 %0, [%1];" : "=r"(a) : "l"(p)); u.w[0] = a;
  } else if constexpr (sizeof(T) == 8) {
    unsigned a, b; asm volatile("ld.cg.v2.u32 {%0, %1}, [%2];" : "=r"(a), "=r"(b) : "l"(p)); u.w[0] = a; u.w[1] = b;
  } else {
    unsigned a, b, c, d; asm volatile("ld.cg.v4.u32 {%0, %1, %2, %3}, [%4];" : "=r"(a), "=r"(b), "=r"(c), "=r"(d) : "l"(p));
    u.w[0] = a; u.w[1] = b; u.w[2] = c; u.w[3] = d;
  }
  return u.v;
}
)NFCXX"},
{"__float2half_rn", R"NFCXX(static inline __half __float2half_rn(float f) { return __float2half(f); }
)NFCXX"},
{"__int2half_rn", R"NFCXX(// exact in float below 2^24, and every larger int is an infinite half either way
static inline __half __int2half_rn(int i) { return __float2half((float)i); }
)NFCXX"},
{"__half2int_rz", R"NFCXX(static inline int __half2int_rz(__half h) { return (int)__half2float(h); }
)NFCXX"},
{"__hgt", R"NFCXX(extern "C" bool __nfcxx_hgt(unsigned short, unsigned short);
static inline bool __hgt(__half a, __half b) { return __nfcxx_hgt(a.x, b.x); }
)NFCXX"},
{"__hlt", R"NFCXX(extern "C" bool __nfcxx_hlt(unsigned short, unsigned short);
static inline bool __hlt(__half a, __half b) { return __nfcxx_hlt(a.x, b.x); }
)NFCXX"},
{"__hge", R"NFCXX(extern "C" bool __nfcxx_hge(unsigned short, unsigned short);
static inline bool __hge(__half a, __half b) { return __nfcxx_hge(a.x, b.x); }
)NFCXX"},
{"__hle", R"NFCXX(extern "C" bool __nfcxx_hle(unsigned short, unsigned short);
static inline bool __hle(__half a, __half b) { return __nfcxx_hle(a.x, b.x); }
)NFCXX"},
{"__heq", R"NFCXX(extern "C" bool __nfcxx_heq(unsigned short, unsigned short);
static inline bool __heq(__half a, __half b) { return __nfcxx_heq(a.x, b.x); }
)NFCXX"},
{"__hne", R"NFCXX(extern "C" bool __nfcxx_hne(unsigned short, unsigned short);
static inline bool __hne(__half a, __half b) { return __nfcxx_hne(a.x, b.x); }
)NFCXX"},
{"__hmin", R"NFCXX(extern "C" unsigned short __nfcxx_hmin(unsigned short, unsigned short);
static inline __half __hmin(__half a, __half b) { return __nfcxx_half_from_bits(__nfcxx_hmin(a.x, b.x)); }
)NFCXX"},
{"__hmul_rn", R"NFCXX(extern "C" unsigned short __nfcxx_hmul_rn(unsigned short, unsigned short);
static inline __half __hmul_rn(__half a, __half b) { return __nfcxx_half_from_bits(__nfcxx_hmul_rn(a.x, b.x)); }
)NFCXX"},
{"atomicExch", R"NFCXX(extern "C" int __nfcxx_atomic_exch_i(int *, int);
extern "C" long long __nfcxx_atomic_exch_l(long long *, long long);
static inline int atomicExch(int *p, int v) { return __nfcxx_atomic_exch_i(p, v); }
static inline unsigned atomicExch(unsigned *p, unsigned v) { return (unsigned)__nfcxx_atomic_exch_i((int *)p, (int)v); }
static inline unsigned long long atomicExch(unsigned long long *p, unsigned long long v) { return (unsigned long long)__nfcxx_atomic_exch_l((long long *)p, (long long)v); }
static inline unsigned long atomicExch(unsigned long *p, unsigned long v) { return (unsigned long)__nfcxx_atomic_exch_l((long long *)p, (long long)v); }
)NFCXX"},
{"h2rcp", R"NFCXX(static inline float __nfcxx_rcp_approx(float x) { float y; asm("rcp.approx.ftz.f32 %0, %1;" : "=f"(y) : "f"(x)); return y; }
static inline __half2 h2rcp(__half2 a) { const unsigned u = __nfcxx_h2_bits(a); return __nfcxx_h2_from_bits(__nfcxx_f22h2_rn(__nfcxx_rcp_approx(__nfcxx_h2_lo(u)), __nfcxx_rcp_approx(__nfcxx_h2_hi(u)))); }
)NFCXX"},
{"__hneg2", R"NFCXX(extern "C" unsigned __nfcxx_h2neg(unsigned);
static inline __half2 __hneg2(__half2 a) { return __nfcxx_h2_from_bits(__nfcxx_h2neg(__nfcxx_h2_bits(a))); }
)NFCXX"},
{"__habs2", R"NFCXX(extern "C" unsigned __nfcxx_h2abs(unsigned);
static inline __half2 __habs2(__half2 a) { return __nfcxx_h2_from_bits(__nfcxx_h2abs(__nfcxx_h2_bits(a))); }
)NFCXX"},
{"__hmin2", R"NFCXX(extern "C" unsigned __nfcxx_h2min(unsigned, unsigned);
static inline __half2 __hmin2(__half2 a, __half2 b) { return __nfcxx_h2_from_bits(__nfcxx_h2min(__nfcxx_h2_bits(a), __nfcxx_h2_bits(b))); }
)NFCXX"},
{"__float2half2_rn", R"NFCXX(static inline __half2 __float2half2_rn(float f) { return __nfcxx_h2_from_bits(__nfcxx_f22h2_rn(f, f)); }
)NFCXX"},
{"__floats2half2_rn", R"NFCXX(static inline __half2 __floats2half2_rn(float a, float b) { return __nfcxx_h2_from_bits(__nfcxx_f22h2_rn(a, b)); }
)NFCXX"},
{"__hgt2_mask", R"NFCXX(extern "C" unsigned __nfcxx_hgt2_mask(unsigned, unsigned);
static inline unsigned __hgt2_mask(__half2 a, __half2 b) { return __nfcxx_hgt2_mask(__nfcxx_h2_bits(a), __nfcxx_h2_bits(b)); }
)NFCXX"},
{"__hlt2_mask", R"NFCXX(extern "C" unsigned __nfcxx_hlt2_mask(unsigned, unsigned);
static inline unsigned __hlt2_mask(__half2 a, __half2 b) { return __nfcxx_hlt2_mask(__nfcxx_h2_bits(a), __nfcxx_h2_bits(b)); }
)NFCXX"},
{"__hge2_mask", R"NFCXX(extern "C" unsigned __nfcxx_hge2_mask(unsigned, unsigned);
static inline unsigned __hge2_mask(__half2 a, __half2 b) { return __nfcxx_hge2_mask(__nfcxx_h2_bits(a), __nfcxx_h2_bits(b)); }
)NFCXX"},
{"__hle2_mask", R"NFCXX(extern "C" unsigned __nfcxx_hle2_mask(unsigned, unsigned);
static inline unsigned __hle2_mask(__half2 a, __half2 b) { return __nfcxx_hle2_mask(__nfcxx_h2_bits(a), __nfcxx_h2_bits(b)); }
)NFCXX"},
{"__heq2_mask", R"NFCXX(extern "C" unsigned __nfcxx_heq2_mask(unsigned, unsigned);
static inline unsigned __heq2_mask(__half2 a, __half2 b) { return __nfcxx_heq2_mask(__nfcxx_h2_bits(a), __nfcxx_h2_bits(b)); }
)NFCXX"},
{"__nv_fp8_storage_t __nv_fp8x2_storage_t __nv_fp8_interpretation_t __nv_saturation_t __NV_E4M3 __NV_E5M2 __NV_SATFINITE __NV_NOSAT", R"NFCXX(typedef unsigned char __nv_fp8_storage_t;
typedef unsigned short __nv_fp8x2_storage_t;
enum __nv_fp8_interpretation_t { __NV_E5M2, __NV_E4M3 };
enum __nv_saturation_t { __NV_NOSAT, __NV_SATFINITE };
)NFCXX"},
{"__nv_cvt_fp8x2_to_halfraw2", R"NFCXX(// cuda_fp8.h's conversion: cvt.f16x2.e4m3x2 from sm_89 on. Else e4m3's 7 bits placed at a half's exponent and
// mantissa are the value over 2^8 (the biases are 15 and 7), subnormals included, so one exact packed multiply gives the
// half. A NaN is the canonical 0x7fff, without its sign.
#ifdef __NFCXX_CPU_FP8
extern "C" unsigned __nfcxx_e4m3x2_h2(unsigned);
#endif
static inline __half2_raw __nv_cvt_fp8x2_to_halfraw2(const __nv_fp8x2_storage_t x, const __nv_fp8_interpretation_t kind) {
  unsigned lo = x & 0xffu, hi = (unsigned)x >> 8, r;
#if __CUDA_ARCH__ >= 890 && !defined(__NFCXX_NO_PTX_FP8)
  if (kind == __NV_E5M2) asm("cvt.rn.f16x2.e5m2x2 %0, %1;" : "=r"(r) : "h"(x));
  else asm("cvt.rn.f16x2.e4m3x2 %0, %1;" : "=r"(r) : "h"(x));
#else
  if (kind == __NV_E5M2) {
    lo <<= 8; hi <<= 8;
    if ((lo & 0x7fffu) > 0x7c00u) lo = 0x7fffu;
    if ((hi & 0x7fffu) > 0x7c00u) hi = 0x7fffu;
    r = lo | (hi << 16);
  } else {
#ifdef __NFCXX_CPU_FP8
    r = __nfcxx_e4m3x2_h2(x);
#else
    r = __nfcxx_h2mul((((lo & 0x7fu) << 7) | ((hi & 0x7fu) << 23)), 0x5c005c00u) | ((lo & 0x80u) << 8) | ((hi & 0x80u) << 24);
    if ((lo & 0x7fu) == 0x7fu) r = (r & 0xffff0000u) | 0x7fffu;
    if ((hi & 0x7fu) == 0x7fu) r = (r & 0xffffu) | 0x7fff0000u;
#endif
  }
#endif
  __half2_raw h; h.x = (unsigned short)r; h.y = (unsigned short)(r >> 16);
  return h;
}
)NFCXX"},
{"__nv_cvt_float2_to_fp8x2", R"NFCXX(// e4m3 with saturation to 448, the class's own conversion; the other modes are a compile error
template <typename S, typename K> static inline __nv_fp8x2_storage_t __nfcxx_f2_to_fp8x2(float2 f) {
#if __CUDA_ARCH__ >= 890 && !defined(__NFCXX_NO_PTX_FP8)
  __nv_fp8x2_storage_t r;
  asm("cvt.rn.satfinite.e4m3x2.f32 %0, %2, %1;" : "=h"(r) : "f"(f.x), "f"(f.y));
  return r;
#else
  return (__nv_fp8x2_storage_t)(__nv_fp8_e4m3(f.x).__x | ((unsigned)__nv_fp8_e4m3(f.y).__x << 8));
#endif
}
template <__nv_saturation_t S, __nv_fp8_interpretation_t K> struct __nfcxx_fp8x2_mode { static_assert(S == __NV_SATFINITE && K == __NV_E4M3, "__nv_cvt_float2_to_fp8x2: only (__NV_SATFINITE, __NV_E4M3) is lowered"); };
#define __nv_cvt_float2_to_fp8x2(f, s, k) __nfcxx_f2_to_fp8x2<__nfcxx_fp8x2_mode<s, k>, __nfcxx_fp8x2_mode<s, k>>(f)
)NFCXX"},
{"__pipeline_memcpy_async", R"NFCXX(extern "C" unsigned int __nfcxx_cvta_generic_to_shared(const void *);
// cuda_pipeline.h: cp.async through L1 for 4 and 8 bytes, around it for 16
static inline void __pipeline_memcpy_async(void *__restrict__ d, const void *__restrict__ s, size_t n, size_t zfill = 0) {
  unsigned a = __nfcxx_cvta_generic_to_shared(d);
  if (zfill != 0) __trap();
  if (n == 16) asm volatile("cp.async.cg.shared.global [%0], [%1], 16;" :: "r"(a), "l"(s));
  else if (n == 8) asm volatile("cp.async.ca.shared.global [%0], [%1], 8;" :: "r"(a), "l"(s));
  else if (n == 4) asm volatile("cp.async.ca.shared.global [%0], [%1], 4;" :: "r"(a), "l"(s));
  else __trap();
}
)NFCXX"},
{"__pipeline_commit", R"NFCXX(static inline void __pipeline_commit(void) { asm volatile("cp.async.commit_group;"); }
)NFCXX"},
{"__pipeline_wait_prior", R"NFCXX(// Waits for every group when N is not 0 (wait_group takes an immediate): a longer wait, never a shorter one.
static inline void __pipeline_wait_prior(unsigned) { asm volatile("cp.async.wait_group 0;"); }
)NFCXX"},
{"__builtin_assume_aligned", R"NFCXX(#define __builtin_assume_aligned(p, ...) (p)
)NFCXX"},
{"__noinline__", R"NFCXX(#define __noinline__ __attribute__((noinline))
)NFCXX"},
{"__grid_constant__", R"NFCXX(#define __grid_constant__
)NFCXX"},
{"dim3", R"NFCXX(struct dim3 { unsigned x, y, z; constexpr dim3(unsigned a = 1, unsigned b = 1, unsigned c = 1) : x(a), y(b), z(c) {} };
)NFCXX"},
{"CUDART_INF_F", R"NFCXX(#define CUDART_INF_F __builtin_huge_valf()
)NFCXX"},
{"integral_constant true_type false_type bool_constant", R"NFCXX(namespace std {
template <class T, T V> struct integral_constant { static constexpr T value = V; typedef T value_type; constexpr operator T() const { return V; } constexpr T operator()() const { return V; } };
template <bool B> using bool_constant = integral_constant<bool, B>;
typedef integral_constant<bool, true> true_type;
typedef integral_constant<bool, false> false_type;
}
)NFCXX"},
{"conditional conditional_t", R"NFCXX(namespace std {
template <bool B, class A, class C> struct conditional { typedef A type; };
template <class A, class C> struct conditional<false, A, C> { typedef C type; };
template <bool B, class A, class C> using conditional_t = typename conditional<B, A, C>::type;
}
)NFCXX"},
{"make_unsigned make_unsigned_t", R"NFCXX(namespace std {
template <class T> struct make_unsigned;
template <> struct make_unsigned<signed char> { typedef unsigned char type; };
template <> struct make_unsigned<char> { typedef unsigned char type; };
template <> struct make_unsigned<unsigned char> { typedef unsigned char type; };
template <> struct make_unsigned<short> { typedef unsigned short type; };
template <> struct make_unsigned<unsigned short> { typedef unsigned short type; };
template <> struct make_unsigned<int> { typedef unsigned type; };
template <> struct make_unsigned<unsigned> { typedef unsigned type; };
template <> struct make_unsigned<long> { typedef unsigned long type; };
template <> struct make_unsigned<unsigned long> { typedef unsigned long type; };
template <> struct make_unsigned<long long> { typedef unsigned long long type; };
template <> struct make_unsigned<unsigned long long> { typedef unsigned long long type; };
template <class T> using make_unsigned_t = typename make_unsigned<T>::type;
}
)NFCXX"},
{"NAN", R"NFCXX(#define NAN __builtin_nanf("")
)NFCXX"},
{"abs", R"NFCXX(static inline int abs(int x) { return x < 0 ? -x : x; }
static inline float abs(float x) { return fabsf(x); }
)NFCXX"},
{"FLT_MIN", R"NFCXX(#define FLT_MIN 1.17549435e-38F
)NFCXX"},
{"FLT_EPSILON", R"NFCXX(#define FLT_EPSILON 1.19209290e-7F
)NFCXX"},
{"exp2f", R"NFCXX(extern "C" float __nfcxx_exp2_approx(float);
static inline float exp2f(float x) { return __nfcxx_exp2_approx(x); }
)NFCXX"},
{"atomicAdd", R"NFCXX(extern "C" int __nfcxx_atomic_add_i(int *, int);
extern "C" float __nfcxx_atomic_add_f(float *, float);
static inline int atomicAdd(int *p, int v) { return __nfcxx_atomic_add_i(p, v); }
static inline unsigned atomicAdd(unsigned *p, unsigned v) { return (unsigned)__nfcxx_atomic_add_i((int *)p, (int)v); }
static inline float atomicAdd(float *p, float v) { return __nfcxx_atomic_add_f(p, v); }
extern "C" long long __nfcxx_atomic_add_l(long long *, long long);
static inline unsigned long long atomicAdd(unsigned long long *p, unsigned long long v) { return (unsigned long long)__nfcxx_atomic_add_l((long long *)p, (long long)v); }
static inline unsigned long atomicAdd(unsigned long *p, unsigned long v) { return (unsigned long)__nfcxx_atomic_add_l((long long *)p, (long long)v); }
)NFCXX"},
{"atomic_ref", R"NFCXX(// cuda::atomic_ref of <cuda/atomic>, for 4-byte objects: loads, stores and additions. A release fences before the access,
// an acquire after it, with the fence of the scope.
namespace cuda {
enum thread_scope { thread_scope_system, thread_scope_device, thread_scope_block };
enum memory_order { memory_order_relaxed, memory_order_consume, memory_order_acquire, memory_order_release, memory_order_acq_rel, memory_order_seq_cst };
template <typename T, thread_scope S = thread_scope_system> class atomic_ref {
  static_assert(sizeof(T) == 4, "cuda::atomic_ref: only 4-byte objects are lowered");
  T *p;
  static void fence() {
    if constexpr (S == thread_scope_system) __threadfence_system();
    else if constexpr (S == thread_scope_device) __threadfence();
    else __threadfence_block();
  }
public:
  explicit atomic_ref(T &x) : p(&x) {}
  T load(memory_order o = memory_order_seq_cst) const {
    if (o == memory_order_seq_cst) fence();
    T v = *(const volatile T *)p;
    if (o != memory_order_relaxed) fence();
    return v;
  }
  void store(T v, memory_order o = memory_order_seq_cst) const {
    if (o != memory_order_relaxed) fence();
    *(volatile T *)p = v;
    if (o == memory_order_seq_cst) fence();
  }
  T fetch_add(T v, memory_order o = memory_order_seq_cst) const {
    if (o != memory_order_relaxed) fence();
    T r = atomicAdd(p, v);
    if (o != memory_order_relaxed) fence();
    return r;
  }
};
}
)NFCXX"},
{"INT8_MIN", R"NFCXX(#define INT8_MIN (-128)
)NFCXX"},
{"INT8_MAX", R"NFCXX(#define INT8_MAX 127
)NFCXX"},
{"UINT8_MAX", R"NFCXX(#define UINT8_MAX 255
)NFCXX"},
{"INT16_MIN", R"NFCXX(#define INT16_MIN (-32768)
)NFCXX"},
{"INT16_MAX", R"NFCXX(#define INT16_MAX 32767
)NFCXX"},
{"UINT16_MAX", R"NFCXX(#define UINT16_MAX 65535
)NFCXX"},
{"INT32_MIN", R"NFCXX(#define INT32_MIN (-2147483647-1)
)NFCXX"},
{"INT32_MAX", R"NFCXX(#define INT32_MAX 2147483647
)NFCXX"},
{"UINT32_MAX", R"NFCXX(#define UINT32_MAX 4294967295U
)NFCXX"},
{"UINT_MAX", R"NFCXX(#define UINT_MAX 4294967295U
)NFCXX"},
{"INT64_MAX", R"NFCXX(#define INT64_MAX 9223372036854775807L
)NFCXX"},
{"INT64_MIN", R"NFCXX(#define INT64_MIN (-9223372036854775807L-1)
)NFCXX"},
{"UINT64_MAX", R"NFCXX(#define UINT64_MAX 18446744073709551615UL
)NFCXX"},
