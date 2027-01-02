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
extern "C" long long __nfcxx_atomic_cas_l(long long *, long long, long long);
static inline long long atomicMin(long long *p, long long v) { long long o = *p; for (;;) { if (o <= v) return o; const long long c = __nfcxx_atomic_cas_l(p, o, v); if (c == o) return o; o = c; } }
)NFCXX"},
{"atomicMax", R"NFCXX(extern "C" int __nfcxx_atomic_max_i(int *, int);
extern "C" int __nfcxx_atomic_umax_i(int *, int);
static inline int atomicMax(int *p, int v) { return __nfcxx_atomic_max_i(p, v); }
static inline unsigned atomicMax(unsigned *p, unsigned v) { return (unsigned)__nfcxx_atomic_umax_i((int *)p, (int)v); }
extern "C" long long __nfcxx_atomic_umax_l(long long *, long long);
static inline unsigned long long atomicMax(unsigned long long *p, unsigned long long v) { return (unsigned long long)__nfcxx_atomic_umax_l((long long *)p, (long long)v); }
static inline unsigned long atomicMax(unsigned long *p, unsigned long v) { return (unsigned long)__nfcxx_atomic_umax_l((long long *)p, (long long)v); }
extern "C" long long __nfcxx_atomic_cas_l(long long *, long long, long long);
static inline long long atomicMax(long long *p, long long v) { long long o = *p; for (;;) { if (o >= v) return o; const long long c = __nfcxx_atomic_cas_l(p, o, v); if (c == o) return o; o = c; } }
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
extern "C" int __nfcxx_atomic_exch_i(int *, int);
static inline float atomicExch(float *p, float v) { union { float f; int i; } a, b; a.f = v; b.i = __nfcxx_atomic_exch_i((int *)p, a.i); return b.f; }
static inline long long atomicExch(long long *p, long long v) { return __nfcxx_atomic_exch_l(p, v); }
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
extern "C" long long __nfcxx_atomic_cas_l(long long *, long long, long long);
static inline double atomicAdd(double *p, double v) {
  union { double d; long long l; } o, n;
  long long *q = (long long *)p;
  o.l = *q;
  for (;;) { n.d = o.d + v; const long long c = __nfcxx_atomic_cas_l(q, o.l, n.l); if (c == o.l) return o.d; o.l = c; }
}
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
{"exp", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_exp(double);
extern "C" float __nfcxx_c_expf(float);
static inline double exp(double x) { return __nfcxx_exp(x); }
static inline float exp(float x) { return __nfcxx_c_expf(x); }
#endif
)NFCXX"},
{"exp2", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_exp2(double);
extern "C" float __nfcxx_c_exp2f(float);
static inline double exp2(double x) { return __nfcxx_exp2(x); }
static inline float exp2(float x) { return __nfcxx_c_exp2f(x); }
#endif
)NFCXX"},
{"expm1", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_expm1(double);
extern "C" float __nfcxx_expm1f(float);
static inline double expm1(double x) { return __nfcxx_expm1(x); }
static inline float expm1(float x) { return __nfcxx_expm1f(x); }
#endif
)NFCXX"},
{"log", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_log(double);
extern "C" float __nfcxx_c_logf(float);
static inline double log(double x) { return __nfcxx_log(x); }
static inline float log(float x) { return __nfcxx_c_logf(x); }
#endif
)NFCXX"},
{"log2", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_log2(double);
extern "C" float __nfcxx_c_log2f(float);
static inline double log2(double x) { return __nfcxx_log2(x); }
static inline float log2(float x) { return __nfcxx_c_log2f(x); }
#endif
)NFCXX"},
{"log10", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_log10(double);
extern "C" float __nfcxx_log10f(float);
static inline double log10(double x) { return __nfcxx_log10(x); }
static inline float log10(float x) { return __nfcxx_log10f(x); }
#endif
)NFCXX"},
{"log1p", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_log1p(double);
extern "C" float __nfcxx_log1pf(float);
static inline double log1p(double x) { return __nfcxx_log1p(x); }
static inline float log1p(float x) { return __nfcxx_log1pf(x); }
#endif
)NFCXX"},
{"sin", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_sin(double);
extern "C" float __nfcxx_sinf(float);
static inline double sin(double x) { return __nfcxx_sin(x); }
static inline float sin(float x) { return __nfcxx_sinf(x); }
#endif
)NFCXX"},
{"cos", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_cos(double);
extern "C" float __nfcxx_cosf(float);
static inline double cos(double x) { return __nfcxx_cos(x); }
static inline float cos(float x) { return __nfcxx_cosf(x); }
#endif
)NFCXX"},
{"tan", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_tan(double);
extern "C" float __nfcxx_tanf(float);
static inline double tan(double x) { return __nfcxx_tan(x); }
static inline float tan(float x) { return __nfcxx_tanf(x); }
#endif
)NFCXX"},
{"asin", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_asin(double);
extern "C" float __nfcxx_asinf(float);
static inline double asin(double x) { return __nfcxx_asin(x); }
static inline float asin(float x) { return __nfcxx_asinf(x); }
#endif
)NFCXX"},
{"acos", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_acos(double);
extern "C" float __nfcxx_acosf(float);
static inline double acos(double x) { return __nfcxx_acos(x); }
static inline float acos(float x) { return __nfcxx_acosf(x); }
#endif
)NFCXX"},
{"atan", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_atan(double);
extern "C" float __nfcxx_atanf(float);
static inline double atan(double x) { return __nfcxx_atan(x); }
static inline float atan(float x) { return __nfcxx_atanf(x); }
#endif
)NFCXX"},
{"sinh", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_sinh(double);
extern "C" float __nfcxx_sinhf(float);
static inline double sinh(double x) { return __nfcxx_sinh(x); }
static inline float sinh(float x) { return __nfcxx_sinhf(x); }
#endif
)NFCXX"},
{"cosh", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_cosh(double);
extern "C" float __nfcxx_coshf(float);
static inline double cosh(double x) { return __nfcxx_cosh(x); }
static inline float cosh(float x) { return __nfcxx_coshf(x); }
#endif
)NFCXX"},
{"tanh", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_tanh(double);
extern "C" float __nfcxx_tanhf(float);
static inline double tanh(double x) { return __nfcxx_tanh(x); }
static inline float tanh(float x) { return __nfcxx_tanhf(x); }
#endif
)NFCXX"},
{"asinh", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_asinh(double);
extern "C" float __nfcxx_asinhf(float);
static inline double asinh(double x) { return __nfcxx_asinh(x); }
static inline float asinh(float x) { return __nfcxx_asinhf(x); }
#endif
)NFCXX"},
{"acosh", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_acosh(double);
extern "C" float __nfcxx_acoshf(float);
static inline double acosh(double x) { return __nfcxx_acosh(x); }
static inline float acosh(float x) { return __nfcxx_acoshf(x); }
#endif
)NFCXX"},
{"atanh", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_atanh(double);
extern "C" float __nfcxx_atanhf(float);
static inline double atanh(double x) { return __nfcxx_atanh(x); }
static inline float atanh(float x) { return __nfcxx_atanhf(x); }
#endif
)NFCXX"},
{"cbrt", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_cbrt(double);
extern "C" float __nfcxx_cbrtf(float);
static inline double cbrt(double x) { return __nfcxx_cbrt(x); }
static inline float cbrt(float x) { return __nfcxx_cbrtf(x); }
#endif
)NFCXX"},
{"erf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_erf(double);
extern "C" float __nfcxx_erff(float);
static inline double erf(double x) { return __nfcxx_erf(x); }
static inline float erf(float x) { return __nfcxx_erff(x); }
#endif
)NFCXX"},
{"erfc", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_erfc(double);
extern "C" float __nfcxx_erfcf(float);
static inline double erfc(double x) { return __nfcxx_erfc(x); }
static inline float erfc(float x) { return __nfcxx_erfcf(x); }
#endif
)NFCXX"},
{"lgamma", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_lgamma(double);
extern "C" float __nfcxx_lgammaf(float);
static inline double lgamma(double x) { return __nfcxx_lgamma(x); }
static inline float lgamma(float x) { return __nfcxx_lgammaf(x); }
#endif
)NFCXX"},
{"tgamma", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_tgamma(double);
extern "C" float __nfcxx_tgammaf(float);
static inline double tgamma(double x) { return __nfcxx_tgamma(x); }
static inline float tgamma(float x) { return __nfcxx_tgammaf(x); }
#endif
)NFCXX"},
{"fabs", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_fabs(double);
extern "C" float __nfcxx_c_fabsf(float);
static inline double fabs(double x) { return __nfcxx_fabs(x); }
static inline float fabs(float x) { return __nfcxx_c_fabsf(x); }
#endif
)NFCXX"},
{"floor", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_floor(double);
extern "C" float __nfcxx_c_floorf(float);
static inline double floor(double x) { return __nfcxx_floor(x); }
static inline float floor(float x) { return __nfcxx_c_floorf(x); }
#endif
)NFCXX"},
{"ceil", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_ceil(double);
extern "C" float __nfcxx_c_ceilf(float);
static inline double ceil(double x) { return __nfcxx_ceil(x); }
static inline float ceil(float x) { return __nfcxx_c_ceilf(x); }
#endif
)NFCXX"},
{"rint", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_rint(double);
extern "C" float __nfcxx_c_rintf(float);
static inline double rint(double x) { return __nfcxx_rint(x); }
static inline float rint(float x) { return __nfcxx_c_rintf(x); }
#endif
)NFCXX"},
{"nearbyint", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_nearbyint(double);
extern "C" float __nfcxx_c_rintf(float);
static inline double nearbyint(double x) { return __nfcxx_nearbyint(x); }
static inline float nearbyint(float x) { return __nfcxx_c_rintf(x); }
#endif
)NFCXX"},
{"logb", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_logb(double);
extern "C" float __nfcxx_logbf(float);
static inline double logb(double x) { return __nfcxx_logb(x); }
static inline float logb(float x) { return __nfcxx_logbf(x); }
#endif
)NFCXX"},
{"atan2", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_atan2(double, double);
extern "C" float __nfcxx_atan2f(float, float);
static inline double atan2(double x, double y) { return __nfcxx_atan2(x, y); }
static inline float atan2(float x, float y) { return __nfcxx_atan2f(x, y); }
#endif
)NFCXX"},
{"hypot", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_hypot(double, double);
extern "C" float __nfcxx_hypotf(float, float);
static inline double hypot(double x, double y) { return __nfcxx_hypot(x, y); }
static inline float hypot(float x, float y) { return __nfcxx_hypotf(x, y); }
#endif
)NFCXX"},
{"fmod", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_fmod(double, double);
extern "C" float __nfcxx_fmodf(float, float);
static inline double fmod(double x, double y) { return __nfcxx_fmod(x, y); }
static inline float fmod(float x, float y) { return __nfcxx_fmodf(x, y); }
#endif
)NFCXX"},
{"copysign", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_copysign(double, double);
extern "C" float __nfcxx_copysignf(float, float);
static inline double copysign(double x, double y) { return __nfcxx_copysign(x, y); }
static inline float copysign(float x, float y) { return __nfcxx_copysignf(x, y); }
#endif
)NFCXX"},
{"fmin", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_fmin(double, double);
extern "C" float __nfcxx_c_fminf(float, float);
static inline double fmin(double x, double y) { return __nfcxx_fmin(x, y); }
static inline float fmin(float x, float y) { return __nfcxx_c_fminf(x, y); }
#endif
)NFCXX"},
{"fmax", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_fmax(double, double);
extern "C" float __nfcxx_c_fmaxf(float, float);
static inline double fmax(double x, double y) { return __nfcxx_fmax(x, y); }
static inline float fmax(float x, float y) { return __nfcxx_c_fmaxf(x, y); }
#endif
)NFCXX"},
{"fdim", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_fdim(double, double);
extern "C" float __nfcxx_fdimf(float, float);
static inline double fdim(double x, double y) { return __nfcxx_fdim(x, y); }
static inline float fdim(float x, float y) { return __nfcxx_fdimf(x, y); }
#endif
)NFCXX"},
{"remainder", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_remainder(double, double);
extern "C" float __nfcxx_remainderf(float, float);
static inline double remainder(double x, double y) { return __nfcxx_remainder(x, y); }
static inline float remainder(float x, float y) { return __nfcxx_remainderf(x, y); }
#endif
)NFCXX"},
{"nextafter", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_nextafter(double, double);
extern "C" float __nfcxx_nextafterf(float, float);
static inline double nextafter(double x, double y) { return __nfcxx_nextafter(x, y); }
static inline float nextafter(float x, float y) { return __nfcxx_nextafterf(x, y); }
#endif
)NFCXX"},
// atan2 for the atan2f, asinf and acosf above the CPU targets (which have the C library's). atan of [0, 1] is a
// constant plus a series of a smaller argument. Under -use_fast_math, and on Metal, which has no double, in float with
// Cephes' polynomial of atanf, as fast as nvcc's; otherwise in double, rounded once.
{"__nfcxx_atan2d", R"NFCXX(#ifndef __NFCXX_CPU__
#if defined(__USE_FAST_MATH__) || defined(__NFCXX_METAL__)
static inline bool __nfcxx_signf(float v) { union { float f; unsigned u; } b; b.f = v; return (b.u >> 31) != 0; }
static inline float __nfcxx_atan2a(float y, float x) { if (x != x || y != y) return x + y; float ax = x < 0.0f ? -x : x, ay = y < 0.0f ? -y : y; if (ax < 1.17549435e-38f) ax = 0.0f; if (ay < 1.17549435e-38f) ay = 0.0f; float hi = ax > ay ? ax : ay, lo = ax > ay ? ay : ax; if (hi > 1e37f) { hi *= 5.421010862427522e-20f; lo *= 5.421010862427522e-20f; } float z = hi == 0.0f ? 0.0f : lo == hi ? 1.0f : lo / hi; float base = 0.0f; if (z > 0.41421356f) { z = (z - 1.0f) / (z + 1.0f); base = 0.78539816f; } const float z2 = z * z; float a = base + ((((8.05374449538e-2f * z2 - 1.38776856032e-1f) * z2 + 1.99777106478e-1f) * z2 - 3.33329491539e-1f) * z2 * z + z); if (ay > ax) a = 1.57079632679f - a; if (__nfcxx_signf(x)) a = 3.14159265359f - a; return __nfcxx_signf(y) ? -a : a; }
#else
static inline double __nfcxx_atan2d(double y, double x) { if (x != x || y != y) return x + y; const double ax = x < 0.0 ? -x : x, ay = y < 0.0 ? -y : y; const double hi = ax > ay ? ax : ay, lo = ax > ay ? ay : ax; double z = hi == 0.0 ? 0.0 : lo == hi ? 1.0 : lo / hi; double base = 0.0; if (z > 0.2679491924311227) { z = (z * 1.7320508075688772 - 1.0) / (1.7320508075688772 + z); base = 0.5235987755982989; } const double z2 = z * z; double p = z, s = z; for (int i = 1; i <= 13; i++) { p = -p * z2; s += p / (double)(2 * i + 1); } double a = base + s; if (ay > ax) a = 1.5707963267948966 - a; if (x < 0.0 || (x == 0.0 && 1.0 / x < 0.0)) a = 3.141592653589793 - a; return y < 0.0 || (y == 0.0 && 1.0 / y < 0.0) ? -a : a; }
#endif
#endif
)NFCXX"},
{"acosf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_acosf(float);
static inline float acosf(float x) { return __nfcxx_acosf(x); }
#else
#if defined(__USE_FAST_MATH__) || defined(__NFCXX_METAL__)
extern "C" float __nfcxx_sqrtf(float);
static inline float acosf(float x) { if (x != x) return x; if (x > 1.0f || x < -1.0f) return 0.0f / 0.0f; return __nfcxx_atan2a(__nfcxx_sqrtf((1.0f - x) * (1.0f + x)), x); }
#else
extern "C" double __nfcxx_sqrt(double);
static inline float acosf(float x) { if (x != x) return x; if (x > 1.0f || x < -1.0f) return 0.0f / 0.0f; const double d = (double)x; return (float)__nfcxx_atan2d(__nfcxx_sqrt((1.0 - d) * (1.0 + d)), d); }
#endif
#endif
)NFCXX"},
{"acoshf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_acoshf(float);
static inline float acoshf(float x) { return __nfcxx_acoshf(x); }
#endif
)NFCXX"},
{"asinf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_asinf(float);
static inline float asinf(float x) { return __nfcxx_asinf(x); }
#else
#if defined(__USE_FAST_MATH__) || defined(__NFCXX_METAL__)
extern "C" float __nfcxx_sqrtf(float);
static inline float asinf(float x) { if (x != x || x == 0.0f) return x; if (x > 1.0f || x < -1.0f) return 0.0f / 0.0f; return __nfcxx_atan2a(x, __nfcxx_sqrtf((1.0f - x) * (1.0f + x))); }
#else
extern "C" double __nfcxx_sqrt(double);
static inline float asinf(float x) { if (x != x || x == 0.0f) return x; if (x > 1.0f || x < -1.0f) return 0.0f / 0.0f; const double d = (double)x; return (float)__nfcxx_atan2d(d, __nfcxx_sqrt((1.0 - d) * (1.0 + d))); }
#endif
#endif
)NFCXX"},
{"asinhf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_asinhf(float);
static inline float asinhf(float x) { return __nfcxx_asinhf(x); }
#endif
)NFCXX"},
{"atanf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_atanf(float);
static inline float atanf(float x) { return __nfcxx_atanf(x); }
#endif
)NFCXX"},
{"atanhf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_atanhf(float);
static inline float atanhf(float x) { return __nfcxx_atanhf(x); }
#endif
)NFCXX"},
{"cbrtf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_cbrtf(float);
static inline float cbrtf(float x) { return __nfcxx_cbrtf(x); }
#endif
)NFCXX"},
{"coshf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_coshf(float);
static inline float coshf(float x) { return __nfcxx_coshf(x); }
#endif
)NFCXX"},
{"erfcf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_erfcf(float);
static inline float erfcf(float x) { return __nfcxx_erfcf(x); }
#endif
)NFCXX"},
{"lgammaf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_lgammaf(float);
static inline float lgammaf(float x) { return __nfcxx_lgammaf(x); }
#endif
)NFCXX"},
{"log10f", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_log10f(float);
static inline float log10f(float x) { return __nfcxx_log10f(x); }
#endif
)NFCXX"},
{"logbf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_logbf(float);
static inline float logbf(float x) { return __nfcxx_logbf(x); }
#endif
)NFCXX"},
{"sinhf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_sinhf(float);
static inline float sinhf(float x) { return __nfcxx_sinhf(x); }
#endif
)NFCXX"},
{"tanf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_tanf(float);
static inline float tanf(float x) { return __nfcxx_tanf(x); }
#else
static inline float tanf(float x) { if (x != x || x == 0.0f) return x; if (x - x != 0.0f) return x - x; const double d = (double)x; const double a = d < 0.0 ? -d : d; const int n = (int)(a * 0.63661977236758134 + 0.5); const double fn = (double)n; const double r = (a - fn * 1.57079632673412561417) - fn * 6.07710050650619224932e-11; const double r2 = r * r; double s = r, t = r, c = 1.0, u = 1.0; for (int i = 1; i <= 8; i++) { t = -t * r2 / (double)((2 * i) * (2 * i + 1)); s += t; } for (int i = 1; i <= 8; i++) { u = -u * r2 / (double)((2 * i - 1) * (2 * i)); c += u; } const double v = (n & 1) ? -c / s : s / c; return (float)(d < 0.0 ? -v : v); }
#endif
)NFCXX"},
{"tgammaf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_tgammaf(float);
static inline float tgammaf(float x) { return __nfcxx_tgammaf(x); }
#endif
)NFCXX"},
{"atan2f", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_atan2f(float, float);
static inline float atan2f(float x, float y) { return __nfcxx_atan2f(x, y); }
#else
#if defined(__USE_FAST_MATH__) || defined(__NFCXX_METAL__)
static inline float atan2f(float y, float x) { return __nfcxx_atan2a(y, x); }
#else
static inline float atan2f(float y, float x) { return (float)__nfcxx_atan2d((double)y, (double)x); }
#endif
#endif
)NFCXX"},
{"copysignf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_copysignf(float, float);
static inline float copysignf(float x, float y) { return __nfcxx_copysignf(x, y); }
#endif
)NFCXX"},
{"fdimf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_fdimf(float, float);
static inline float fdimf(float x, float y) { return __nfcxx_fdimf(x, y); }
#endif
)NFCXX"},
// fmodf above the CPU targets is on the bits: exact, and no subnormal is flushed by -use_fast_math, which would leave
// a loop of float doublings at 0 for ever.
{"fmodf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_fmodf(float, float);
static inline float fmodf(float x, float y) { return __nfcxx_fmodf(x, y); }
#else
static inline float fmodf(float x, float y) { union { float f; unsigned u; } a, b, o; a.f = x; b.f = y; const unsigned ax = a.u & 0x7fffffffu, ay = b.u & 0x7fffffffu, sign = a.u & 0x80000000u; if (ax > 0x7f800000u || ay > 0x7f800000u) return x + y; if (ax == 0x7f800000u || ay == 0u) return 0.0f / 0.0f; if (ax < ay) return x; int ex = (int)(ax >> 23), ey = (int)(ay >> 23); unsigned mx = ax & 0x007fffffu, my = ay & 0x007fffffu; if (ex) mx |= 0x00800000u; else ex = 1; if (ey) my |= 0x00800000u; else ey = 1; while (mx < 0x00800000u) { mx <<= 1; ex--; } while (my < 0x00800000u) { my <<= 1; ey--; } for (; ex > ey; ex--) { if (mx >= my) mx -= my; mx <<= 1; } if (mx >= my) mx -= my; if (mx) { while (mx < 0x00800000u) { mx <<= 1; ex--; } } o.u = sign | (!mx ? 0u : ex > 0 ? (mx - 0x00800000u) | ((unsigned)ex << 23) : mx >> (1 - ex)); return o.f; }
#endif
)NFCXX"},
{"hypotf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_hypotf(float, float);
static inline float hypotf(float x, float y) { return __nfcxx_hypotf(x, y); }
#endif
)NFCXX"},
{"nextafterf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_nextafterf(float, float);
static inline float nextafterf(float x, float y) { return __nfcxx_nextafterf(x, y); }
#endif
)NFCXX"},
{"remainderf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_remainderf(float, float);
static inline float remainderf(float x, float y) { return __nfcxx_remainderf(x, y); }
#endif
)NFCXX"},
{"fma", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_fma(double, double, double);
static inline double fma(double x, double y, double z) { return __nfcxx_fma(x, y, z); }
#endif
)NFCXX"},
{"ilogb", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" int __nfcxx_ilogb(double);
static inline int ilogb(double x) { return __nfcxx_ilogb(x); }
#endif
)NFCXX"},
{"ilogbf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" int __nfcxx_ilogbf(float);
static inline int ilogbf(float x) { return __nfcxx_ilogbf(x); }
#endif
)NFCXX"},
{"scalbn", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_scalbn(double, int);
static inline double scalbn(double x, int n) { return __nfcxx_scalbn(x, n); }
#endif
)NFCXX"},
{"scalbnf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_scalbnf(float, int);
static inline float scalbnf(float x, int n) { return __nfcxx_scalbnf(x, n); }
#endif
)NFCXX"},
{"lround", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_round(double);
static inline long lround(double x) { return (long)__nfcxx_round(x); }
#endif
)NFCXX"},
{"lroundf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_roundf(float);
static inline long lroundf(float x) { return (long)__nfcxx_roundf(x); }
#endif
)NFCXX"},
{"llround", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_round(double);
static inline long long llround(double x) { return (long long)__nfcxx_round(x); }
#endif
)NFCXX"},
{"llroundf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_roundf(float);
static inline long long llroundf(float x) { return (long long)__nfcxx_roundf(x); }
#endif
)NFCXX"},
{"lrint", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_rint(double);
static inline long lrint(double x) { return (long)__nfcxx_rint(x); }
#endif
)NFCXX"},
{"lrintf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_c_rintf(float);
static inline long lrintf(float x) { return (long)__nfcxx_c_rintf(x); }
#endif
)NFCXX"},
{"llrint", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_rint(double);
static inline long long llrint(double x) { return (long long)__nfcxx_rint(x); }
#endif
)NFCXX"},
{"llrintf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_c_rintf(float);
static inline long long llrintf(float x) { return (long long)__nfcxx_c_rintf(x); }
#endif
)NFCXX"},
{"signbit", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_copysign(double, double);
extern "C" float __nfcxx_copysignf(float, float);
static inline bool signbit(double x) { return __nfcxx_copysign(1.0, x) < 0.0; }
static inline bool signbit(float x) { return __nfcxx_copysignf(1.0f, x) < 0.0f; }
#endif
)NFCXX"},
{"frexp", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" int __nfcxx_ilogb(double);
extern "C" double __nfcxx_scalbn(double, int);
static inline double frexp(double x, int *e) { if (x == 0.0 || x != x || x - x != 0.0) { *e = 0; return x; } const int k = __nfcxx_ilogb(x) + 1; *e = k; return __nfcxx_scalbn(x, -k); }
#endif
)NFCXX"},
{"frexpf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" int __nfcxx_ilogbf(float);
extern "C" float __nfcxx_scalbnf(float, int);
static inline float frexpf(float x, int *e) { if (x == 0.0f || x != x || x - x != 0.0f) { *e = 0; return x; } const int k = __nfcxx_ilogbf(x) + 1; *e = k; return __nfcxx_scalbnf(x, -k); }
#endif
)NFCXX"},
{"modf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_trunc(double);
extern "C" double __nfcxx_copysign(double, double);
static inline double modf(double x, double *i) { const double t = __nfcxx_trunc(x); *i = t; return x - x != 0.0 && x == x ? __nfcxx_copysign(0.0, x) : __nfcxx_copysign(x - t, x); }
#endif
)NFCXX"},
{"modff", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_trunc(double);
extern "C" float __nfcxx_copysignf(float, float);
static inline float modff(float x, float *i) { const float t = (float)__nfcxx_trunc((double)x); *i = t; return x - x != 0.0f && x == x ? __nfcxx_copysignf(0.0f, x) : __nfcxx_copysignf(x - t, x); }
#endif
)NFCXX"},
{"malloc", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" void *__nfcxx_malloc(unsigned long long);
static inline void *malloc(size_t n) { return __nfcxx_malloc((unsigned long long)n); }
#endif
)NFCXX"},
{"free", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" void __nfcxx_free(void *);
static inline void free(void *p) { __nfcxx_free(p); }
#endif
)NFCXX"},
{"memcmp", R"NFCXX(static inline int memcmp(const void *x, const void *y, size_t n) { const unsigned char *a = (const unsigned char *)x, *b = (const unsigned char *)y; for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1; return 0; }
)NFCXX"},
{"memmove", R"NFCXX(static inline void *memmove(void *d, const void *s, size_t n) { unsigned char *a = (unsigned char *)d; const unsigned char *b = (const unsigned char *)s; if (a < b) for (size_t i = 0; i < n; i++) a[i] = b[i]; else for (size_t i = n; i > 0; i--) a[i - 1] = b[i - 1]; return d; }
)NFCXX"},
{"strlen", R"NFCXX(static inline size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
)NFCXX"},
{"strcmp", R"NFCXX(static inline int strcmp(const char *a, const char *b) { for (;; a++, b++) { const unsigned char x = (unsigned char)*a, y = (unsigned char)*b; if (x != y) return x < y ? -1 : 1; if (!x) return 0; } }
)NFCXX"},
{"strncmp", R"NFCXX(static inline int strncmp(const char *a, const char *b, size_t n) { for (; n; a++, b++, n--) { const unsigned char x = (unsigned char)*a, y = (unsigned char)*b; if (x != y) return x < y ? -1 : 1; if (!x) return 0; } return 0; }
)NFCXX"},
{"labs", R"NFCXX(static inline long labs(long x) { return x < 0 ? -x : x; }
)NFCXX"},
{"llabs", R"NFCXX(static inline long long llabs(long long x) { return x < 0 ? -x : x; }
)NFCXX"},
{"atomicXor", R"NFCXX(extern "C" int __nfcxx_atomic_cas_i(int *, int, int);
extern "C" long long __nfcxx_atomic_cas_l(long long *, long long, long long);
static inline int atomicXor(int *p, int v) { int o = *p; for (;;) { const int c = __nfcxx_atomic_cas_i(p, o, o ^ v); if (c == o) return o; o = c; } }
static inline unsigned atomicXor(unsigned *p, unsigned v) { return (unsigned)atomicXor((int *)p, (int)v); }
static inline unsigned long long atomicXor(unsigned long long *p, unsigned long long v) { long long *q = (long long *)p; long long o = *q; for (;;) { const long long c = __nfcxx_atomic_cas_l(q, o, o ^ (long long)v); if (c == o) return (unsigned long long)o; o = c; } }
)NFCXX"},
{"atomicInc", R"NFCXX(extern "C" int __nfcxx_atomic_cas_i(int *, int, int);
static inline unsigned atomicInc(unsigned *p, unsigned v) { int *q = (int *)p; int o = *q; for (;;) { const int c = __nfcxx_atomic_cas_i(q, o, (unsigned)o >= v ? 0 : o + 1); if (c == o) return (unsigned)o; o = c; } }
)NFCXX"},
{"atomicDec", R"NFCXX(extern "C" int __nfcxx_atomic_cas_i(int *, int, int);
static inline unsigned atomicDec(unsigned *p, unsigned v) { int *q = (int *)p; int o = *q; for (;;) { const int c = __nfcxx_atomic_cas_i(q, o, o == 0 || (unsigned)o > v ? (int)v : o - 1); if (c == o) return (unsigned)o; o = c; } }
)NFCXX"},
{"__brev", R"NFCXX(extern "C" unsigned __nfcxx_brev(unsigned);
static inline unsigned __brev(unsigned x) { return __nfcxx_brev(x); }
)NFCXX"},
{"__brevll", R"NFCXX(extern "C" unsigned __nfcxx_brev(unsigned);
static inline unsigned long long __brevll(unsigned long long x) { return ((unsigned long long)__nfcxx_brev((unsigned)x) << 32) | __nfcxx_brev((unsigned)(x >> 32)); }
)NFCXX"},
{"__mulhi", R"NFCXX(static inline int __mulhi(int x, int y) { return (int)(((long long)x * (long long)y) >> 32); }
)NFCXX"},
{"__umul64hi", R"NFCXX(static inline unsigned long long __umul64hi(unsigned long long x, unsigned long long y) {
  const unsigned long long a = x >> 32, b = x & 0xffffffffull, c = y >> 32, d = y & 0xffffffffull;
  const unsigned long long bd = b * d, ad = a * d, bc = b * c, mid = (bd >> 32) + (ad & 0xffffffffull) + (bc & 0xffffffffull);
  return a * c + (ad >> 32) + (bc >> 32) + (mid >> 32);
}
)NFCXX"},
{"__mul64hi", R"NFCXX(static inline long long __mul64hi(long long x, long long y) {
  unsigned long long h = __umul64hi((unsigned long long)x, (unsigned long long)y);
  if (x < 0) h -= (unsigned long long)y;
  if (y < 0) h -= (unsigned long long)x;
  return (long long)h;
}
)NFCXX"},
{"__rhadd", R"NFCXX(static inline int __rhadd(int x, int y) { return (int)(((long long)x + (long long)y + 1) >> 1); }
)NFCXX"},
{"__uhadd", R"NFCXX(static inline unsigned __uhadd(unsigned x, unsigned y) { return (unsigned)(((unsigned long long)x + y) >> 1); }
)NFCXX"},
{"__urhadd", R"NFCXX(static inline unsigned __urhadd(unsigned x, unsigned y) { return (unsigned)(((unsigned long long)x + y + 1) >> 1); }
)NFCXX"},
{"__sad", R"NFCXX(static inline unsigned __sad(int x, int y, unsigned z) { return z + (x > y ? (unsigned)x - (unsigned)y : (unsigned)y - (unsigned)x); }
)NFCXX"},
{"__usad", R"NFCXX(static inline unsigned __usad(unsigned x, unsigned y, unsigned z) { return z + (x > y ? x - y : y - x); }
)NFCXX"},
{"__umul24", R"NFCXX(static inline unsigned __umul24(unsigned x, unsigned y) { return (x & 0xffffffu) * (y & 0xffffffu); }
)NFCXX"},
{"umin", R"NFCXX(static inline unsigned umin(unsigned x, unsigned y) { return x < y ? x : y; }
)NFCXX"},
{"umax", R"NFCXX(static inline unsigned umax(unsigned x, unsigned y) { return x > y ? x : y; }
)NFCXX"},
{"llmin", R"NFCXX(static inline long long llmin(long long x, long long y) { return x < y ? x : y; }
)NFCXX"},
{"llmax", R"NFCXX(static inline long long llmax(long long x, long long y) { return x > y ? x : y; }
)NFCXX"},
{"ullmin", R"NFCXX(static inline unsigned long long ullmin(unsigned long long x, unsigned long long y) { return x < y ? x : y; }
)NFCXX"},
{"ullmax", R"NFCXX(static inline unsigned long long ullmax(unsigned long long x, unsigned long long y) { return x > y ? x : y; }
)NFCXX"},
{"__activemask", R"NFCXX(extern "C" unsigned __nfcxx_ballot_sync(unsigned, int);
static inline unsigned __activemask(void) { return __nfcxx_ballot_sync(0xffffffffu, 1); }
)NFCXX"},
{"__double_as_longlong", R"NFCXX(static inline long long __double_as_longlong(double x) { union { double d; long long l; } u; u.d = x; return u.l; }
)NFCXX"},
{"__longlong_as_double", R"NFCXX(static inline double __longlong_as_double(long long x) { union { double d; long long l; } u; u.l = x; return u.d; }
)NFCXX"},
{"__double2hiint", R"NFCXX(static inline int __double2hiint(double x) { return (int)(__double_as_longlong(x) >> 32); }
)NFCXX"},
{"__double2loint", R"NFCXX(static inline int __double2loint(double x) { return (int)__double_as_longlong(x); }
)NFCXX"},
{"__hiloint2double", R"NFCXX(static inline double __hiloint2double(int hi, int lo) { return __longlong_as_double((long long)(((unsigned long long)(unsigned)hi << 32) | (unsigned)lo)); }
)NFCXX"},
{"__double2float_rn", R"NFCXX(static inline float __double2float_rn(double x) { return (float)x; }
)NFCXX"},
{"__double2int_rz", R"NFCXX(static inline int __double2int_rz(double x) { return (int)x; }
)NFCXX"},
{"__double2uint_rz", R"NFCXX(static inline unsigned __double2uint_rz(double x) { return (unsigned)x; }
)NFCXX"},
{"__double2ll_rz", R"NFCXX(static inline long long __double2ll_rz(double x) { return (long long)x; }
)NFCXX"},
{"__double2ull_rz", R"NFCXX(static inline unsigned long long __double2ull_rz(double x) { return (unsigned long long)x; }
)NFCXX"},
{"__float2ull_rz", R"NFCXX(static inline unsigned long long __float2ull_rz(float x) { return (unsigned long long)x; }
)NFCXX"},
{"__int2double_rn", R"NFCXX(static inline double __int2double_rn(int x) { return (double)x; }
)NFCXX"},
{"__uint2double_rn", R"NFCXX(static inline double __uint2double_rn(unsigned x) { return (double)x; }
)NFCXX"},
{"__ll2double_rn", R"NFCXX(static inline double __ll2double_rn(long long x) { return (double)x; }
)NFCXX"},
{"__ull2double_rn", R"NFCXX(static inline double __ull2double_rn(unsigned long long x) { return (double)x; }
)NFCXX"},
{"__int2float_rn", R"NFCXX(static inline float __int2float_rn(int x) { return (float)x; }
)NFCXX"},
{"__uint2float_rn", R"NFCXX(static inline float __uint2float_rn(unsigned x) { return (float)x; }
)NFCXX"},
{"__ll2float_rn", R"NFCXX(static inline float __ll2float_rn(long long x) { return (float)x; }
)NFCXX"},
{"__ull2float_rn", R"NFCXX(static inline float __ull2float_rn(unsigned long long x) { return (float)x; }
)NFCXX"},
{"__dadd_rn", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline double __dadd_rn(double x, double y) { return x + y; }
#endif
)NFCXX"},
{"__dsub_rn", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline double __dsub_rn(double x, double y) { return x - y; }
#endif
)NFCXX"},
{"__dmul_rn", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_fma(double, double, double);
static inline double __dmul_rn(double x, double y) { return __nfcxx_fma(x, y, -0.0); }
#endif
)NFCXX"},
{"__ddiv_rn", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline double __ddiv_rn(double x, double y) { return x / y; }
#endif
)NFCXX"},
{"__fma_rn", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_fma(double, double, double);
static inline double __fma_rn(double x, double y, double z) { return __nfcxx_fma(x, y, z); }
#endif
)NFCXX"},
{"__dsqrt_rn", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_sqrt(double);
static inline double __dsqrt_rn(double x) { return __nfcxx_sqrt(x); }
#endif
)NFCXX"},
{"__drcp_rn", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline double __drcp_rn(double x) { return 1.0 / x; }
#endif
)NFCXX"},
{"rsqrt", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_sqrt(double);
static inline double rsqrt(double x) { return 1.0 / __nfcxx_sqrt(x); }
#endif
)NFCXX"},
{"rcbrt", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_cbrt(double);
static inline double rcbrt(double x) { return 1.0 / __nfcxx_cbrt(x); }
#endif
)NFCXX"},
{"rcbrtf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_cbrtf(float);
static inline float rcbrtf(float x) { return 1.0f / __nfcxx_cbrtf(x); }
#endif
)NFCXX"},
{"sinpi", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_fmod(double, double);
extern "C" double __nfcxx_sin(double);
static inline double sinpi(double x) { const double r = __nfcxx_fmod(x, 2.0); return r == 0.0 ? x * 0.0 : r == 1.0 || r == -1.0 ? (r > 0.0 ? 0.0 : -0.0) : __nfcxx_sin(3.14159265358979323846 * r); }
#endif
)NFCXX"},
{"sinpif", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline float sinpif(float x) { return (float)sinpi((double)x); }
#endif
)NFCXX"},
{"cospi", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_fmod(double, double);
extern "C" double __nfcxx_cos(double);
static inline double cospi(double x) { const double r = __nfcxx_fmod(x, 2.0); return r == 0.5 || r == -0.5 || r == 1.5 || r == -1.5 ? 0.0 : __nfcxx_cos(3.14159265358979323846 * r); }
#endif
)NFCXX"},
{"cospif", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline float cospif(float x) { return (float)cospi((double)x); }
#endif
)NFCXX"},
{"exp10", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_pow(double, double);
static inline double exp10(double x) { return __nfcxx_pow(10.0, x); }
#endif
)NFCXX"},
{"exp10f", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_pow(double, double);
static inline float exp10f(float x) { return (float)__nfcxx_pow(10.0, (double)x); }
#endif
)NFCXX"},
{"fdivide", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline double fdivide(double x, double y) { return x / y; }
#endif
)NFCXX"},
{"fdividef", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline float fdividef(float x, float y) { return x / y; }
#endif
)NFCXX"},
{"sincos", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_sin(double);
extern "C" double __nfcxx_cos(double);
static inline void sincos(double x, double *s, double *c) { *s = __nfcxx_sin(x); *c = __nfcxx_cos(x); }
#endif
)NFCXX"},
{"sincosf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_sin(double);
extern "C" double __nfcxx_cos(double);
static inline void sincosf(float x, float *s, float *c) { *s = (float)__nfcxx_sin((double)x); *c = (float)__nfcxx_cos((double)x); }
#endif
)NFCXX"},
{"sincospi", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline void sincospi(double x, double *s, double *c) { *s = sinpi(x); *c = cospi(x); }
#endif
)NFCXX"},
{"sincospif", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline void sincospif(float x, float *s, float *c) { *s = sinpif(x); *c = cospif(x); }
#endif
)NFCXX"},
{"normcdf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_erfc(double);
static inline double normcdf(double x) { return 0.5 * __nfcxx_erfc(-x * 0.70710678118654752440); }
#endif
)NFCXX"},
{"normcdff", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline float normcdff(float x) { return (float)normcdf((double)x); }
#endif
)NFCXX"},
{"__float2int_rd", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_c_floorf(float);
static inline int __float2int_rd(float x) { return (int)__nfcxx_c_floorf(x); }
#endif
)NFCXX"},
{"__float2int_ru", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" float __nfcxx_c_ceilf(float);
static inline int __float2int_ru(float x) { return (int)__nfcxx_c_ceilf(x); }
#endif
)NFCXX"},
{"alloca", R"NFCXX(#ifdef __NFCXX_CPU__   // on the thread's stack until the function returns (a macro: a function's would end with it)
extern "C" void *__nfcxx_alloca(unsigned long long);
#define alloca(n) __nfcxx_alloca((unsigned long long)(n))
#endif
)NFCXX"},
{"j0", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_j0(double);
static inline double j0(double x) { return __nfcxx_j0(x); }
#endif
)NFCXX"},
{"j0f", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_j0(double);
static inline float j0f(float x) { return (float)__nfcxx_j0((double)x); }
#endif
)NFCXX"},
{"j1", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_j1(double);
static inline double j1(double x) { return __nfcxx_j1(x); }
#endif
)NFCXX"},
{"j1f", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_j1(double);
static inline float j1f(float x) { return (float)__nfcxx_j1((double)x); }
#endif
)NFCXX"},
{"y0", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_y0(double);
static inline double y0(double x) { return __nfcxx_y0(x); }
#endif
)NFCXX"},
{"y0f", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_y0(double);
static inline float y0f(float x) { return (float)__nfcxx_y0((double)x); }
#endif
)NFCXX"},
{"y1", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_y1(double);
static inline double y1(double x) { return __nfcxx_y1(x); }
#endif
)NFCXX"},
{"y1f", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_y1(double);
static inline float y1f(float x) { return (float)__nfcxx_y1((double)x); }
#endif
)NFCXX"},
{"jn", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_jn(int, double);
static inline double jn(int n, double x) { return __nfcxx_jn(n, x); }
#endif
)NFCXX"},
{"jnf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_jn(int, double);
static inline float jnf(int n, float x) { return (float)__nfcxx_jn(n, (double)x); }
#endif
)NFCXX"},
{"yn", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_yn(int, double);
static inline double yn(int n, double x) { return __nfcxx_yn(n, x); }
#endif
)NFCXX"},
{"ynf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_yn(int, double);
static inline float ynf(int n, float x) { return (float)__nfcxx_yn(n, (double)x); }
#endif
)NFCXX"},
{"erfcinv", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_erfc(double);
extern "C" double __nfcxx_exp(double);
extern "C" double __nfcxx_log(double);
extern "C" double __nfcxx_sqrt(double);
// erfc(x) = q: a first value from Winitzki's formula, then Halley's steps on erfc (which keeps a small q's digits)
static inline double erfcinv(double q) {
  if (q != q || q < 0.0 || q > 2.0) return 0.0 / 0.0;
  if (q == 0.0) return 1.0 / 0.0;
  if (q == 2.0) return -1.0 / 0.0;
  if (q > 1.0) return -erfcinv(2.0 - q);
  const double l = __nfcxx_log(q * (2.0 - q)), a = 0.147, b = 2.0 / (3.14159265358979323846 * a) + 0.5 * l;
  double x = __nfcxx_sqrt(__nfcxx_sqrt(b * b - l / a) - b);
  for (int k = 0; k < 4; k++) {
    const double g = __nfcxx_erfc(x) - q, d = -1.12837916709551257390 * __nfcxx_exp(-x * x);
    x -= g / (d + x * g);
  }
  return x;
}
#endif
)NFCXX"},
{"erfinv", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_erf(double);
extern "C" double __nfcxx_exp(double);
// erf(x) = y: by erfcinv's start, then Halley's steps on erf below one half and on erfc above
static inline double erfinv(double y) {
  if (y != y || y < -1.0 || y > 1.0) return 0.0 / 0.0;
  if (y < 0.0) return -erfinv(-y);
  if (y > 0.5) return erfcinv(1.0 - y);
  double x = erfcinv(1.0 - y);
  for (int k = 0; k < 2; k++) {
    const double f = __nfcxx_erf(x) - y, d = 1.12837916709551257390 * __nfcxx_exp(-x * x);
    x -= f / (d + x * f);
  }
  return x;
}
#endif
)NFCXX"},
{"erfinvf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline float erfinvf(float y) { return (float)erfinv((double)y); }
#endif
)NFCXX"},
{"erfcinvf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline float erfcinvf(float q) { return (float)erfcinv((double)q); }
#endif
)NFCXX"},
{"normcdfinv", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline double normcdfinv(double p) { return -1.41421356237309504880 * erfcinv(2.0 * p); }
#endif
)NFCXX"},
{"normcdfinvf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline float normcdfinvf(float p) { return (float)normcdfinv((double)p); }
#endif
)NFCXX"},
{"erfcx", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
extern "C" double __nfcxx_erfc(double);
extern "C" double __nfcxx_exp(double);
// exp(x^2) erfc(x): the product while both factors are numbers, then the series in 1 / x^2
static inline double erfcx(double x) {
  if (x < 25.0) return __nfcxx_exp(x * x) * __nfcxx_erfc(x);
  const double r = 1.0 / (x * x);
  return 0.56418958354775628695 / x * (1.0 + r * (-0.5 + r * (0.75 + r * (-1.875 + r * 6.5625))));
}
#endif
)NFCXX"},
{"erfcxf", R"NFCXX(#ifdef __NFCXX_CPU__   // the C library's, which a processor and a DSP have (lib/cuda/cpu/nfcxx_kernel.h)
static inline float erfcxf(float x) { return (float)erfcx((double)x); }
#endif
)NFCXX"},
{"std::min", R"NFCXX(namespace std {
template <class T> constexpr const T &min(const T &a, const T &b) { return b < a ? b : a; }
template <class T, class C> constexpr const T &min(const T &a, const T &b, C c) { return c(b, a) ? b : a; }
}
)NFCXX"},
{"std::max", R"NFCXX(namespace std {
template <class T> constexpr const T &max(const T &a, const T &b) { return a < b ? b : a; }
template <class T, class C> constexpr const T &max(const T &a, const T &b, C c) { return c(a, b) ? b : a; }
}
)NFCXX"},
{"std::clamp", R"NFCXX(namespace std {
template <class T> constexpr const T &clamp(const T &v, const T &lo, const T &hi) { return v < lo ? lo : hi < v ? hi : v; }
}
)NFCXX"},
{"std::remove_reference std::remove_reference_t", R"NFCXX(namespace std {
template <class T> struct remove_reference { typedef T type; };
template <class T> struct remove_reference<T &> { typedef T type; };
template <class T> struct remove_reference<T &&> { typedef T type; };
template <class T> using remove_reference_t = typename remove_reference<T>::type;
}
)NFCXX"},
{"std::move", R"NFCXX(namespace std {
template <class T> constexpr typename std::remove_reference<T>::type &&move(T &&t) { return static_cast<typename std::remove_reference<T>::type &&>(t); }
}
)NFCXX"},
{"std::forward", R"NFCXX(namespace std {
template <class T> constexpr T &&forward(typename std::remove_reference<T>::type &t) { return static_cast<T &&>(t); }
template <class T> constexpr T &&forward(typename std::remove_reference<T>::type &&t) { return static_cast<T &&>(t); }
}
)NFCXX"},
{"std::swap", R"NFCXX(namespace std {
template <class T> constexpr void swap(T &a, T &b) { T t = std::move(a); a = std::move(b); b = std::move(t); }
}
)NFCXX"},
{"std::exchange", R"NFCXX(namespace std {
template <class T, class U = T> constexpr T exchange(T &obj, U &&value) { T old = std::move(obj); obj = std::forward<U>(value); return old; }
}
)NFCXX"},
{"std::abs", R"NFCXX(namespace std {
constexpr int abs(int x) { return x < 0 ? -x : x; }
constexpr long abs(long x) { return x < 0 ? -x : x; }
constexpr long long abs(long long x) { return x < 0 ? -x : x; }
inline float abs(float x) { return ::fabsf(x); }
inline double abs(double x) { union { double d; unsigned long long u; } v; v.d = x; v.u &= 0x7fffffffffffffffull; return v.d; }
}
)NFCXX"},
{"std::isnan", R"NFCXX(namespace std {
constexpr bool isnan(float x) { return x != x; }
constexpr bool isnan(double x) { return x != x; }
}
)NFCXX"},
{"std::isinf", R"NFCXX(namespace std {
constexpr bool isinf(float x) { return x == x && x - x != 0.0f; }
constexpr bool isinf(double x) { return x == x && x - x != 0.0; }
}
)NFCXX"},
{"std::isfinite", R"NFCXX(namespace std {
constexpr bool isfinite(float x) { return x - x == 0.0f; }
constexpr bool isfinite(double x) { return x - x == 0.0; }
}
)NFCXX"},
{"std::signbit", R"NFCXX(namespace std {
inline bool signbit(float x) { union { float f; unsigned u; } v; v.f = x; return (v.u >> 31) != 0; }
inline bool signbit(double x) { union { double d; unsigned long long u; } v; v.d = x; return (v.u >> 63) != 0; }
}
)NFCXX"},
{"std::sqrt", R"NFCXX(namespace std {
inline float sqrt(float x) { return ::sqrtf(x); }
inline double sqrt(double x) { return ::sqrt(x); }
}
)NFCXX"},
{"std::fabs", R"NFCXX(namespace std {
inline float fabs(float x) { return ::fabsf(x); }
#ifdef __NFCXX_CPU__
inline double fabs(double x) { return ::fabs(x); }
#endif
}
)NFCXX"},
{"std::floor", R"NFCXX(namespace std {
inline float floor(float x) { return ::floorf(x); }
#ifdef __NFCXX_CPU__
inline double floor(double x) { return ::floor(x); }
#endif
}
)NFCXX"},
{"std::ceil", R"NFCXX(namespace std {
inline float ceil(float x) { return ::ceilf(x); }
#ifdef __NFCXX_CPU__
inline double ceil(double x) { return ::ceil(x); }
#endif
}
)NFCXX"},
{"std::trunc", R"NFCXX(namespace std {
inline float trunc(float x) { return ::truncf(x); }
inline double trunc(double x) { return ::trunc(x); }
}
)NFCXX"},
{"std::round", R"NFCXX(namespace std {
inline float round(float x) { return ::roundf(x); }
inline double round(double x) { return ::round(x); }
}
)NFCXX"},
{"std::rint", R"NFCXX(namespace std {
inline float rint(float x) { return ::rintf(x); }
#ifdef __NFCXX_CPU__
inline double rint(double x) { return ::rint(x); }
#endif
}
)NFCXX"},
{"std::exp", R"NFCXX(namespace std {
inline float exp(float x) { return ::expf(x); }
#ifdef __NFCXX_CPU__
inline double exp(double x) { return ::exp(x); }
#endif
}
)NFCXX"},
{"std::log", R"NFCXX(namespace std {
inline float log(float x) { return ::logf(x); }
#ifdef __NFCXX_CPU__
inline double log(double x) { return ::log(x); }
#endif
}
)NFCXX"},
{"std::log2", R"NFCXX(namespace std {
inline float log2(float x) { return ::log2f(x); }
#ifdef __NFCXX_CPU__
inline double log2(double x) { return ::log2(x); }
#endif
}
)NFCXX"},
{"std::pow", R"NFCXX(namespace std {
inline float pow(float x, float y) { return ::powf(x, y); }
inline double pow(double x, double y) { return ::pow(x, y); }
}
)NFCXX"},
{"std::sin", R"NFCXX(namespace std {
inline float sin(float x) { return ::sinf(x); }
#ifdef __NFCXX_CPU__
inline double sin(double x) { return ::sin(x); }
#endif
}
)NFCXX"},
{"std::cos", R"NFCXX(namespace std {
inline float cos(float x) { return ::cosf(x); }
#ifdef __NFCXX_CPU__
inline double cos(double x) { return ::cos(x); }
#endif
}
)NFCXX"},
{"std::tanh", R"NFCXX(namespace std {
inline float tanh(float x) { return ::tanhf(x); }
#ifdef __NFCXX_CPU__
inline double tanh(double x) { return ::tanh(x); }
#endif
}
)NFCXX"},
{"std::erf", R"NFCXX(namespace std {
inline float erf(float x) { return ::erff(x); }
#ifdef __NFCXX_CPU__
inline double erf(double x) { return ::erf(x); }
#endif
}
)NFCXX"},
{"std::expm1", R"NFCXX(namespace std {
inline float expm1(float x) { return ::expm1f(x); }
#ifdef __NFCXX_CPU__
inline double expm1(double x) { return ::expm1(x); }
#endif
}
)NFCXX"},
{"std::log1p", R"NFCXX(namespace std {
inline float log1p(float x) { return ::log1pf(x); }
#ifdef __NFCXX_CPU__
inline double log1p(double x) { return ::log1p(x); }
#endif
}
)NFCXX"},
{"std::fmin", R"NFCXX(namespace std {
inline float fmin(float x, float y) { return ::fminf(x, y); }
#ifdef __NFCXX_CPU__
inline double fmin(double x, double y) { return ::fmin(x, y); }
#endif
}
)NFCXX"},
{"std::fmax", R"NFCXX(namespace std {
inline float fmax(float x, float y) { return ::fmaxf(x, y); }
#ifdef __NFCXX_CPU__
inline double fmax(double x, double y) { return ::fmax(x, y); }
#endif
}
)NFCXX"},
{"std::fma", R"NFCXX(namespace std {
inline float fma(float x, float y, float z) { return ::fmaf(x, y, z); }
#ifdef __NFCXX_CPU__
inline double fma(double x, double y, double z) { return ::fma(x, y, z); }
#endif
}
)NFCXX"},
{"std::exp2", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float exp2(float x) { return ::exp2f(x); }
inline double exp2(double x) { return ::exp2(x); }
}
#endif
)NFCXX"},
{"std::log10", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float log10(float x) { return ::log10f(x); }
inline double log10(double x) { return ::log10(x); }
}
#endif
)NFCXX"},
{"std::tan", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float tan(float x) { return ::tanf(x); }
inline double tan(double x) { return ::tan(x); }
}
#endif
)NFCXX"},
{"std::asin", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float asin(float x) { return ::asinf(x); }
inline double asin(double x) { return ::asin(x); }
}
#endif
)NFCXX"},
{"std::acos", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float acos(float x) { return ::acosf(x); }
inline double acos(double x) { return ::acos(x); }
}
#endif
)NFCXX"},
{"std::atan", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float atan(float x) { return ::atanf(x); }
inline double atan(double x) { return ::atan(x); }
}
#endif
)NFCXX"},
{"std::sinh", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float sinh(float x) { return ::sinhf(x); }
inline double sinh(double x) { return ::sinh(x); }
}
#endif
)NFCXX"},
{"std::cosh", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float cosh(float x) { return ::coshf(x); }
inline double cosh(double x) { return ::cosh(x); }
}
#endif
)NFCXX"},
{"std::asinh", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float asinh(float x) { return ::asinhf(x); }
inline double asinh(double x) { return ::asinh(x); }
}
#endif
)NFCXX"},
{"std::acosh", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float acosh(float x) { return ::acoshf(x); }
inline double acosh(double x) { return ::acosh(x); }
}
#endif
)NFCXX"},
{"std::atanh", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float atanh(float x) { return ::atanhf(x); }
inline double atanh(double x) { return ::atanh(x); }
}
#endif
)NFCXX"},
{"std::cbrt", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float cbrt(float x) { return ::cbrtf(x); }
inline double cbrt(double x) { return ::cbrt(x); }
}
#endif
)NFCXX"},
{"std::erfc", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float erfc(float x) { return ::erfcf(x); }
inline double erfc(double x) { return ::erfc(x); }
}
#endif
)NFCXX"},
{"std::lgamma", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float lgamma(float x) { return ::lgammaf(x); }
inline double lgamma(double x) { return ::lgamma(x); }
}
#endif
)NFCXX"},
{"std::tgamma", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float tgamma(float x) { return ::tgammaf(x); }
inline double tgamma(double x) { return ::tgamma(x); }
}
#endif
)NFCXX"},
{"std::nearbyint", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float nearbyint(float x) { return ::nearbyintf(x); }
inline double nearbyint(double x) { return ::nearbyint(x); }
}
#endif
)NFCXX"},
{"std::logb", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float logb(float x) { return ::logbf(x); }
inline double logb(double x) { return ::logb(x); }
}
#endif
)NFCXX"},
{"std::atan2", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float atan2(float x, float y) { return ::atan2f(x, y); }
inline double atan2(double x, double y) { return ::atan2(x, y); }
}
#endif
)NFCXX"},
{"std::hypot", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float hypot(float x, float y) { return ::hypotf(x, y); }
inline double hypot(double x, double y) { return ::hypot(x, y); }
}
#endif
)NFCXX"},
{"std::fmod", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float fmod(float x, float y) { return ::fmodf(x, y); }
inline double fmod(double x, double y) { return ::fmod(x, y); }
}
#endif
)NFCXX"},
{"std::copysign", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float copysign(float x, float y) { return ::copysignf(x, y); }
inline double copysign(double x, double y) { return ::copysign(x, y); }
}
#endif
)NFCXX"},
{"std::fdim", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float fdim(float x, float y) { return ::fdimf(x, y); }
inline double fdim(double x, double y) { return ::fdim(x, y); }
}
#endif
)NFCXX"},
{"std::remainder", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float remainder(float x, float y) { return ::remainderf(x, y); }
inline double remainder(double x, double y) { return ::remainder(x, y); }
}
#endif
)NFCXX"},
{"std::nextafter", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline float nextafter(float x, float y) { return ::nextafterf(x, y); }
inline double nextafter(double x, double y) { return ::nextafter(x, y); }
}
#endif
)NFCXX"},
{"std::lround", R"NFCXX(#ifdef __NFCXX_CPU__
namespace std {
inline long lround(float x) { return ::lroundf(x); }
inline long lround(double x) { return ::lround(x); }
}
#endif
)NFCXX"},
{"std::numeric_limits", R"NFCXX(namespace std {
template <class T> struct numeric_limits { static constexpr bool is_specialized = false; };
#define __NFCXX_INT_LIMITS(T, SIGNED, MIN, MAX, DIGITS) \
  template <> struct numeric_limits<T> { \
    static constexpr bool is_specialized = true, is_integer = true, is_signed = SIGNED, is_exact = true, has_infinity = false, has_quiet_NaN = false; \
    static constexpr int digits = DIGITS; \
    static constexpr T min() { return MIN; } \
    static constexpr T max() { return MAX; } \
    static constexpr T lowest() { return MIN; } \
    static constexpr T epsilon() { return 0; } \
    static constexpr T infinity() { return 0; } \
    static constexpr T quiet_NaN() { return 0; } \
  };
__NFCXX_INT_LIMITS(bool, false, false, true, 1)
__NFCXX_INT_LIMITS(char, true, -128, 127, 7)
__NFCXX_INT_LIMITS(signed char, true, -128, 127, 7)
__NFCXX_INT_LIMITS(unsigned char, false, 0, 255, 8)
__NFCXX_INT_LIMITS(short, true, -32768, 32767, 15)
__NFCXX_INT_LIMITS(unsigned short, false, 0, 65535, 16)
__NFCXX_INT_LIMITS(int, true, -2147483647 - 1, 2147483647, 31)
__NFCXX_INT_LIMITS(unsigned, false, 0u, 4294967295u, 32)
__NFCXX_INT_LIMITS(long, true, -9223372036854775807L - 1, 9223372036854775807L, 63)
__NFCXX_INT_LIMITS(unsigned long, false, 0ul, 18446744073709551615ul, 64)
__NFCXX_INT_LIMITS(long long, true, -9223372036854775807LL - 1, 9223372036854775807LL, 63)
__NFCXX_INT_LIMITS(unsigned long long, false, 0ull, 18446744073709551615ull, 64)
#undef __NFCXX_INT_LIMITS
template <> struct numeric_limits<float> {
  static constexpr bool is_specialized = true, is_integer = false, is_signed = true, is_exact = false, has_infinity = true, has_quiet_NaN = true;
  static constexpr int digits = 24;
  static constexpr float min() { return 1.17549435e-38F; }
  static constexpr float max() { return 3.40282347e+38F; }
  static constexpr float lowest() { return -3.40282347e+38F; }
  static constexpr float epsilon() { return 1.19209290e-7F; }
  static constexpr float denorm_min() { return 1.40129846e-45F; }
  static constexpr float infinity() { return __builtin_huge_valf(); }
  static constexpr float quiet_NaN() { return __builtin_nanf(""); }
};
template <> struct numeric_limits<double> {
  static constexpr bool is_specialized = true, is_integer = false, is_signed = true, is_exact = false, has_infinity = true, has_quiet_NaN = true;
  static constexpr int digits = 53;
  static constexpr double min() { return 2.2250738585072014e-308; }
  static constexpr double max() { return 1.7976931348623157e+308; }
  static constexpr double lowest() { return -1.7976931348623157e+308; }
  static constexpr double epsilon() { return 2.2204460492503131e-16; }
  static constexpr double denorm_min() { return 4.9406564584124654e-324; }
  static constexpr double infinity() { return __builtin_huge_val(); }
  static constexpr double quiet_NaN() { return __builtin_nan(""); }
};
}
)NFCXX"},
{"std::pair std::make_pair", R"NFCXX(namespace std {
template <class A, class B> struct pair {
  A first; B second;
  typedef A first_type; typedef B second_type;
  constexpr pair() : first(), second() {}
  constexpr pair(const A &a, const B &b) : first(a), second(b) {}
  template <class C, class D> constexpr pair(const pair<C, D> &o) : first(o.first), second(o.second) {}
};
template <class A, class B> constexpr bool operator==(const pair<A, B> &x, const pair<A, B> &y) { return x.first == y.first && x.second == y.second; }
template <class A, class B> constexpr bool operator!=(const pair<A, B> &x, const pair<A, B> &y) { return !(x == y); }
template <class A, class B> constexpr bool operator<(const pair<A, B> &x, const pair<A, B> &y) { return x.first < y.first || (!(y.first < x.first) && x.second < y.second); }
template <class A, class B> constexpr pair<A, B> make_pair(A a, B b) { return pair<A, B>(a, b); }
}
)NFCXX"},
{"std::array", R"NFCXX(namespace std {
template <class T, unsigned long N> struct array {
  T _v[N ? N : 1];
  typedef T value_type; typedef unsigned long size_type; typedef T *iterator; typedef const T *const_iterator;
  constexpr T &operator[](unsigned long i) { return _v[i]; }
  constexpr const T &operator[](unsigned long i) const { return _v[i]; }
  constexpr T &front() { return _v[0]; }
  constexpr const T &front() const { return _v[0]; }
  constexpr T &back() { return _v[N - 1]; }
  constexpr const T &back() const { return _v[N - 1]; }
  constexpr T *data() { return _v; }
  constexpr const T *data() const { return _v; }
  constexpr T *begin() { return _v; }
  constexpr const T *begin() const { return _v; }
  constexpr T *end() { return _v + N; }
  constexpr const T *end() const { return _v + N; }
  constexpr unsigned long size() const { return N; }
  constexpr bool empty() const { return N == 0; }
  constexpr void fill(const T &x) { for (unsigned long i = 0; i < N; i++) _v[i] = x; }
};
}
)NFCXX"},
{"std::enable_if std::enable_if_t", R"NFCXX(namespace std {
template <bool B, class T = void> struct enable_if {};
template <class T> struct enable_if<true, T> { typedef T type; };
template <bool B, class T = void> using enable_if_t = typename enable_if<B, T>::type;
}
)NFCXX"},
{"std::remove_const std::remove_const_t std::remove_volatile std::remove_cv std::remove_cv_t std::decay std::decay_t", R"NFCXX(namespace std {
template <class T> struct remove_const { typedef T type; };
template <class T> struct remove_const<const T> { typedef T type; };
template <class T> struct remove_volatile { typedef T type; };
template <class T> struct remove_volatile<volatile T> { typedef T type; };
template <class T> struct remove_cv { typedef typename remove_volatile<typename remove_const<T>::type>::type type; };
template <class T> using remove_const_t = typename remove_const<T>::type;
template <class T> using remove_cv_t = typename remove_cv<T>::type;
// (decay without the array and function cases: of a value, a reference or a qualified type)
template <class T> struct decay { typedef typename remove_cv<typename std::remove_reference<T>::type>::type type; };
template <class T> using decay_t = typename decay<T>::type;
}
)NFCXX"},
{"std::is_integral std::is_integral_v std::is_floating_point std::is_floating_point_v std::is_arithmetic std::is_arithmetic_v std::is_signed std::is_signed_v std::is_unsigned std::is_unsigned_v", R"NFCXX(namespace std {
template <class T> struct __nfcxx_is_int { static constexpr bool value = false; };
#define __NFCXX_IS_INT(T) template <> struct __nfcxx_is_int<T> { static constexpr bool value = true; };
__NFCXX_IS_INT(bool) __NFCXX_IS_INT(char) __NFCXX_IS_INT(signed char) __NFCXX_IS_INT(unsigned char) __NFCXX_IS_INT(short) __NFCXX_IS_INT(unsigned short)
__NFCXX_IS_INT(int) __NFCXX_IS_INT(unsigned) __NFCXX_IS_INT(long) __NFCXX_IS_INT(unsigned long) __NFCXX_IS_INT(long long) __NFCXX_IS_INT(unsigned long long)
#undef __NFCXX_IS_INT
template <class T> struct __nfcxx_is_fp { static constexpr bool value = false; };
template <> struct __nfcxx_is_fp<float> { static constexpr bool value = true; };
template <> struct __nfcxx_is_fp<double> { static constexpr bool value = true; };
template <class T> struct __nfcxx_bare { typedef T type; };
template <class T> struct __nfcxx_bare<const T> { typedef T type; };
template <class T> struct __nfcxx_bare<volatile T> { typedef T type; };
template <class T> struct __nfcxx_bare<const volatile T> { typedef T type; };
template <class T> struct is_integral { static constexpr bool value = __nfcxx_is_int<typename __nfcxx_bare<T>::type>::value; constexpr operator bool() const { return value; } };
template <class T> struct is_floating_point { static constexpr bool value = __nfcxx_is_fp<typename __nfcxx_bare<T>::type>::value; constexpr operator bool() const { return value; } };
template <class T> struct is_arithmetic { static constexpr bool value = is_integral<T>::value || is_floating_point<T>::value; constexpr operator bool() const { return value; } };
template <class T, bool = is_arithmetic<T>::value> struct is_signed { static constexpr bool value = false; };
template <class T> struct is_signed<T, true> { static constexpr bool value = T(-1) < T(0); };
template <class T, bool = is_arithmetic<T>::value> struct is_unsigned { static constexpr bool value = false; };
template <class T> struct is_unsigned<T, true> { static constexpr bool value = T(0) < T(-1); };
template <class T> constexpr bool is_integral_v = is_integral<T>::value;
template <class T> constexpr bool is_floating_point_v = is_floating_point<T>::value;
template <class T> constexpr bool is_arithmetic_v = is_arithmetic<T>::value;
template <class T> constexpr bool is_signed_v = is_signed<T>::value;
template <class T> constexpr bool is_unsigned_v = is_unsigned<T>::value;
}
)NFCXX"},
{"__nfcxx_placement_new", R"NFCXX(inline void *operator new(unsigned long, void *p) noexcept { return p; }
inline void *operator new[](unsigned long, void *p) noexcept { return p; }
)NFCXX"},
{"std::less std::greater std::less_equal std::greater_equal std::equal_to std::not_equal_to std::plus std::minus std::multiplies std::divides std::modulus std::negate std::logical_and std::logical_or std::bit_and std::bit_or std::bit_xor", R"NFCXX(namespace std {
#define __NFCXX_BINARY(NAME, OP) \
  template <class T = void> struct NAME { constexpr auto operator()(const T &a, const T &b) const -> decltype(a OP b) { return a OP b; } }; \
  template <> struct NAME<void> { template <class A, class B> constexpr auto operator()(const A &a, const B &b) const -> decltype(a OP b) { return a OP b; } };
__NFCXX_BINARY(less, <) __NFCXX_BINARY(greater, >) __NFCXX_BINARY(less_equal, <=) __NFCXX_BINARY(greater_equal, >=) __NFCXX_BINARY(equal_to, ==)
__NFCXX_BINARY(not_equal_to, !=) __NFCXX_BINARY(plus, +) __NFCXX_BINARY(minus, -) __NFCXX_BINARY(multiplies, *) __NFCXX_BINARY(divides, /)
__NFCXX_BINARY(modulus, %) __NFCXX_BINARY(logical_and, &&) __NFCXX_BINARY(logical_or, ||) __NFCXX_BINARY(bit_and, &) __NFCXX_BINARY(bit_or, |) __NFCXX_BINARY(bit_xor, ^)
#undef __NFCXX_BINARY
template <class T = void> struct negate { constexpr T operator()(const T &a) const { return -a; } };
template <> struct negate<void> { template <class A> constexpr auto operator()(const A &a) const -> decltype(-a) { return -a; } };
}
)NFCXX"},
{"std::begin std::end std::size std::data std::distance std::advance std::next std::prev", R"NFCXX(namespace std {
template <class T, unsigned long N> constexpr T *begin(T (&a)[N]) { return a; }
template <class T, unsigned long N> constexpr T *end(T (&a)[N]) { return a + N; }
template <class C> constexpr auto begin(C &c) -> decltype(c.begin()) { return c.begin(); }
template <class C> constexpr auto end(C &c) -> decltype(c.end()) { return c.end(); }
template <class C> constexpr auto begin(const C &c) -> decltype(c.begin()) { return c.begin(); }
template <class C> constexpr auto end(const C &c) -> decltype(c.end()) { return c.end(); }
template <class T, unsigned long N> constexpr unsigned long size(const T (&)[N]) { return N; }
template <class C> constexpr auto size(const C &c) -> decltype(c.size()) { return c.size(); }
template <class T, unsigned long N> constexpr T *data(T (&a)[N]) { return a; }
template <class C> constexpr auto data(C &c) -> decltype(c.data()) { return c.data(); }
template <class It> constexpr long distance(It a, It b) { return b - a; }
template <class It, class D> constexpr void advance(It &it, D n) { it += n; }
template <class It> constexpr It next(It it, long n = 1) { return it + n; }
template <class It> constexpr It prev(It it, long n = 1) { return it - n; }
}
)NFCXX"},
{"std::fill std::fill_n std::copy std::copy_n std::copy_if std::copy_backward std::for_each std::transform std::generate std::iota std::swap_ranges std::reverse std::replace", R"NFCXX(namespace std {
template <class It, class T> constexpr void fill(It first, It last, const T &v) { for (; first != last; ++first) *first = v; }
template <class It, class N, class T> constexpr It fill_n(It first, N n, const T &v) { for (; n > 0; --n, ++first) *first = v; return first; }
template <class In, class Out> constexpr Out copy(In first, In last, Out out) { for (; first != last; ++first, ++out) *out = *first; return out; }
template <class In, class N, class Out> constexpr Out copy_n(In first, N n, Out out) { for (; n > 0; --n, ++first, ++out) *out = *first; return out; }
template <class In, class Out, class P> constexpr Out copy_if(In first, In last, Out out, P pred) { for (; first != last; ++first) if (pred(*first)) { *out = *first; ++out; } return out; }
template <class In, class Out> constexpr Out copy_backward(In first, In last, Out out) { while (first != last) *--out = *--last; return out; }
template <class It, class F> constexpr F for_each(It first, It last, F f) { for (; first != last; ++first) f(*first); return f; }
template <class In, class Out, class F> constexpr Out transform(In first, In last, Out out, F f) { for (; first != last; ++first, ++out) *out = f(*first); return out; }
template <class In, class In2, class Out, class F> constexpr Out transform(In first, In last, In2 second, Out out, F f) { for (; first != last; ++first, ++second, ++out) *out = f(*first, *second); return out; }
template <class It, class G> constexpr void generate(It first, It last, G g) { for (; first != last; ++first) *first = g(); }
template <class It, class T> constexpr void iota(It first, It last, T v) { for (; first != last; ++first, ++v) *first = v; }
template <class A, class B> constexpr B swap_ranges(A first, A last, B second) { for (; first != last; ++first, ++second) { auto t = *first; *first = *second; *second = t; } return second; }
template <class It> constexpr void reverse(It first, It last) { while (first != last && first != --last) { auto t = *first; *first = *last; *last = t; ++first; } }
template <class It, class T> constexpr void replace(It first, It last, const T &old, const T &v) { for (; first != last; ++first) if (*first == old) *first = v; }
}
)NFCXX"},
{"std::find std::find_if std::find_if_not std::count std::count_if std::all_of std::any_of std::none_of std::equal std::min_element std::max_element std::is_sorted std::adjacent_find", R"NFCXX(namespace std {
template <class It, class T> constexpr It find(It first, It last, const T &v) { for (; first != last; ++first) if (*first == v) return first; return last; }
template <class It, class P> constexpr It find_if(It first, It last, P pred) { for (; first != last; ++first) if (pred(*first)) return first; return last; }
template <class It, class P> constexpr It find_if_not(It first, It last, P pred) { for (; first != last; ++first) if (!pred(*first)) return first; return last; }
template <class It, class T> constexpr long count(It first, It last, const T &v) { long n = 0; for (; first != last; ++first) if (*first == v) n++; return n; }
template <class It, class P> constexpr long count_if(It first, It last, P pred) { long n = 0; for (; first != last; ++first) if (pred(*first)) n++; return n; }
template <class It, class P> constexpr bool all_of(It first, It last, P pred) { for (; first != last; ++first) if (!pred(*first)) return false; return true; }
template <class It, class P> constexpr bool any_of(It first, It last, P pred) { for (; first != last; ++first) if (pred(*first)) return true; return false; }
template <class It, class P> constexpr bool none_of(It first, It last, P pred) { for (; first != last; ++first) if (pred(*first)) return false; return true; }
template <class A, class B> constexpr bool equal(A first, A last, B second) { for (; first != last; ++first, ++second) if (!(*first == *second)) return false; return true; }
template <class It> constexpr It min_element(It first, It last) { It m = first; if (first != last) for (++first; first != last; ++first) if (*first < *m) m = first; return m; }
template <class It, class C> constexpr It min_element(It first, It last, C c) { It m = first; if (first != last) for (++first; first != last; ++first) if (c(*first, *m)) m = first; return m; }
template <class It> constexpr It max_element(It first, It last) { It m = first; if (first != last) for (++first; first != last; ++first) if (*m < *first) m = first; return m; }
template <class It, class C> constexpr It max_element(It first, It last, C c) { It m = first; if (first != last) for (++first; first != last; ++first) if (c(*m, *first)) m = first; return m; }
template <class It> constexpr bool is_sorted(It first, It last) { if (first != last) for (It n = first; ++n != last; first = n) if (*n < *first) return false; return true; }
template <class It, class C> constexpr bool is_sorted(It first, It last, C c) { if (first != last) for (It n = first; ++n != last; first = n) if (c(*n, *first)) return false; return true; }
template <class It> constexpr It adjacent_find(It first, It last) { if (first != last) for (It n = first; ++n != last; first = n) if (*first == *n) return first; return last; }
}
)NFCXX"},
{"std::lower_bound std::upper_bound std::binary_search std::equal_range", R"NFCXX(namespace std {
template <class It, class T, class C> constexpr It lower_bound(It first, It last, const T &v, C c) { long n = last - first; while (n > 0) { const long h = n / 2; if (c(first[h], v)) { first += h + 1; n -= h + 1; } else n = h; } return first; }
template <class It, class T> constexpr It lower_bound(It first, It last, const T &v) { long n = last - first; while (n > 0) { const long h = n / 2; if (first[h] < v) { first += h + 1; n -= h + 1; } else n = h; } return first; }
template <class It, class T, class C> constexpr It upper_bound(It first, It last, const T &v, C c) { long n = last - first; while (n > 0) { const long h = n / 2; if (!c(v, first[h])) { first += h + 1; n -= h + 1; } else n = h; } return first; }
template <class It, class T> constexpr It upper_bound(It first, It last, const T &v) { long n = last - first; while (n > 0) { const long h = n / 2; if (!(v < first[h])) { first += h + 1; n -= h + 1; } else n = h; } return first; }
template <class It, class T> constexpr bool binary_search(It first, It last, const T &v) { first = std::lower_bound(first, last, v); return first != last && !(v < *first); }
}
)NFCXX"},
{"std::sort std::stable_sort std::nth_element std::partial_sort", R"NFCXX(namespace std {
// (a heap sort: no recursion and no second array; stable_sort is by insertion, for the short ranges of a kernel)
template <class It, class C> constexpr void __nfcxx_sift(It a, long n, long i, C &c) {
  for (;;) {
    long m = i;
    const long l = 2 * i + 1, r = l + 1;
    if (l < n && c(a[m], a[l])) m = l;
    if (r < n && c(a[m], a[r])) m = r;
    if (m == i) return;
    auto t = a[i]; a[i] = a[m]; a[m] = t;
    i = m;
  }
}
template <class It, class C> constexpr void sort(It first, It last, C c) {
  const long n = last - first;
  for (long i = n / 2 - 1; i >= 0; i--) __nfcxx_sift(first, n, i, c);
  for (long e = n - 1; e > 0; e--) { auto t = first[0]; first[0] = first[e]; first[e] = t; __nfcxx_sift(first, e, 0, c); }
}
template <class It> constexpr void sort(It first, It last) { std::sort(first, last, [](const auto &x, const auto &y) { return x < y; }); }
template <class It, class C> constexpr void stable_sort(It first, It last, C c) {
  const long n = last - first;
  for (long i = 1; i < n; i++) { auto v = first[i]; long j = i; for (; j > 0 && c(v, first[j - 1]); j--) first[j] = first[j - 1]; first[j] = v; }
}
template <class It> constexpr void stable_sort(It first, It last) { std::stable_sort(first, last, [](const auto &x, const auto &y) { return x < y; }); }
template <class It> constexpr void nth_element(It first, It, It last) { std::sort(first, last); }
template <class It, class C> constexpr void nth_element(It first, It, It last, C c) { std::sort(first, last, c); }
template <class It> constexpr void partial_sort(It first, It, It last) { std::sort(first, last); }
}
)NFCXX"},
{"std::accumulate std::inner_product std::partial_sum std::adjacent_difference std::reduce", R"NFCXX(namespace std {
template <class It, class T> constexpr T accumulate(It first, It last, T init) { for (; first != last; ++first) init = init + *first; return init; }
template <class It, class T, class Op> constexpr T accumulate(It first, It last, T init, Op op) { for (; first != last; ++first) init = op(init, *first); return init; }
template <class It, class T> constexpr T reduce(It first, It last, T init) { for (; first != last; ++first) init = init + *first; return init; }
template <class A, class B, class T> constexpr T inner_product(A first, A last, B second, T init) { for (; first != last; ++first, ++second) init = init + *first * *second; return init; }
template <class In, class Out> constexpr Out partial_sum(In first, In last, Out out) { if (first == last) return out; auto s = *first; *out = s; for (++first, ++out; first != last; ++first, ++out) { s = s + *first; *out = s; } return out; }
template <class In, class Out> constexpr Out adjacent_difference(In first, In last, Out out) { if (first == last) return out; auto p = *first; *out = p; for (++first, ++out; first != last; ++first, ++out) { auto v = *first; *out = v - p; p = v; } return out; }
}
)NFCXX"},
{"std::gcd std::lcm std::midpoint std::lerp", R"NFCXX(namespace std {
template <class T> constexpr T gcd(T a, T b) { if (a < 0) a = -a; if (b < 0) b = -b; while (b) { const T t = a % b; a = b; b = t; } return a; }
template <class T> constexpr T lcm(T a, T b) { return a && b ? (a / std::gcd(a, b)) * b : 0; }
constexpr int midpoint(int a, int b) { return (int)(((long long)a + b - (a > b)) >> 1) + (a > b); }
constexpr float midpoint(float a, float b) { return a * 0.5f + b * 0.5f; }
constexpr double midpoint(double a, double b) { return a * 0.5 + b * 0.5; }
constexpr float lerp(float a, float b, float t) { return a + t * (b - a); }
constexpr double lerp(double a, double b, double t) { return a + t * (b - a); }
}
)NFCXX"},
{"std::popcount std::countl_zero std::countr_zero std::has_single_bit std::bit_width std::rotl std::rotr std::bit_floor std::bit_ceil", R"NFCXX(namespace std {
// (<bit> on the unsigned types, as loops over the bits: the optimizer and the device's instructions are another matter)
template <class T> constexpr int popcount(T x) { int n = 0; for (; x; x &= (T)(x - 1)) n++; return n; }
template <class T> constexpr int countl_zero(T x) { int n = 0; for (T m = (T)((T)1 << (sizeof(T) * 8 - 1)); m && !(x & m); m >>= 1) n++; return n; }
template <class T> constexpr int countr_zero(T x) { if (!x) return (int)(sizeof(T) * 8); int n = 0; for (; !(x & 1); x >>= 1) n++; return n; }
template <class T> constexpr bool has_single_bit(T x) { return x && !(x & (T)(x - 1)); }
template <class T> constexpr int bit_width(T x) { return (int)(sizeof(T) * 8) - std::countl_zero(x); }
template <class T> constexpr T rotl(T x, int s) { const int w = (int)(sizeof(T) * 8), r = ((s % w) + w) % w; return r ? (T)((x << r) | (x >> (w - r))) : x; }
template <class T> constexpr T rotr(T x, int s) { const int w = (int)(sizeof(T) * 8), r = ((s % w) + w) % w; return r ? (T)((x >> r) | (x << (w - r))) : x; }
template <class T> constexpr T bit_floor(T x) { return x ? (T)((T)1 << (std::bit_width(x) - 1)) : 0; }
template <class T> constexpr T bit_ceil(T x) { return x <= 1 ? (T)1 : (T)((T)1 << std::bit_width((T)(x - 1))); }
}
)NFCXX"},
{"std::tuple std::make_tuple std::get std::tie std::tuple_size std::tuple_element std::tuple_size_v std::tuple_element_t", R"NFCXX(namespace std {
template <class... T> struct tuple;
template <> struct tuple<> {
  constexpr tuple() {}
  template <class... U> constexpr tuple &operator=(const tuple<U...> &) { return *this; }
};
template <class H, class... R> struct tuple<H, R...> {
  H _h; tuple<R...> _r;
  constexpr tuple() : _h(), _r() {}
  constexpr tuple(const H &h, const R &...r) : _h(h), _r(r...) {}
  template <class G, class... S> constexpr tuple(const tuple<G, S...> &o) : _h(o._h), _r(o._r) {}
  template <class G, class... S> constexpr tuple &operator=(const tuple<G, S...> &o) { _h = o._h; _r = o._r; return *this; }
};
template <class T> struct tuple_size;
template <class... T> struct tuple_size<tuple<T...>> { static constexpr unsigned long value = sizeof...(T); };
template <class T> struct tuple_size<const T> : tuple_size<T> {};
template <class T> constexpr unsigned long tuple_size_v = tuple_size<T>::value;
template <unsigned long I, class T> struct tuple_element;
template <unsigned long I, class H, class... R> struct tuple_element<I, tuple<H, R...>> : tuple_element<I - 1, tuple<R...>> {};
template <class H, class... R> struct tuple_element<0, tuple<H, R...>> { typedef H type; };
template <unsigned long I, class T> struct tuple_element<I, const T> { typedef const typename tuple_element<I, T>::type type; };
template <unsigned long I, class T> using tuple_element_t = typename tuple_element<I, T>::type;
template <unsigned long I, class H, class... R> constexpr typename tuple_element<I, tuple<H, R...>>::type &get(tuple<H, R...> &t) {
  if constexpr (I == 0) return t._h; else return std::get<I - 1>(t._r);
}
template <unsigned long I, class H, class... R> constexpr const typename tuple_element<I, tuple<H, R...>>::type &get(const tuple<H, R...> &t) {
  if constexpr (I == 0) return t._h; else return std::get<I - 1>(t._r);
}
template <unsigned long I, class H, class... R> constexpr typename tuple_element<I, tuple<H, R...>>::type &&get(tuple<H, R...> &&t) {
  if constexpr (I == 0) return static_cast<H &&>(t._h); else return std::get<I - 1>(static_cast<tuple<R...> &&>(t._r));
}
template <class... T> constexpr tuple<T...> make_tuple(T... t) { return tuple<T...>(t...); }
template <class... T> constexpr tuple<T &...> tie(T &...t) { return tuple<T &...>(t...); }
}
)NFCXX"},
{"std::complex", R"NFCXX(namespace std {
template <class T> struct complex {
  T _re, _im;
  typedef T value_type;
  constexpr complex(T r = T(), T i = T()) : _re(r), _im(i) {}
  template <class U> constexpr complex(const complex<U> &o) : _re((T)o.real()), _im((T)o.imag()) {}
  constexpr T real() const { return _re; }
  constexpr T imag() const { return _im; }
  constexpr void real(T v) { _re = v; }
  constexpr void imag(T v) { _im = v; }
  constexpr complex &operator+=(const complex &o) { _re += o._re; _im += o._im; return *this; }
  constexpr complex &operator-=(const complex &o) { _re -= o._re; _im -= o._im; return *this; }
  constexpr complex &operator*=(const complex &o) { const T r = _re * o._re - _im * o._im, i = _re * o._im + _im * o._re; _re = r; _im = i; return *this; }
  constexpr complex &operator/=(const complex &o) { const T d = o._re * o._re + o._im * o._im, r = (_re * o._re + _im * o._im) / d, i = (_im * o._re - _re * o._im) / d; _re = r; _im = i; return *this; }
  constexpr complex &operator+=(T v) { _re += v; return *this; }
  constexpr complex &operator-=(T v) { _re -= v; return *this; }
  constexpr complex &operator*=(T v) { _re *= v; _im *= v; return *this; }
  constexpr complex &operator/=(T v) { _re /= v; _im /= v; return *this; }
};
template <class T> constexpr complex<T> operator+(complex<T> a, const complex<T> &b) { return a += b; }
template <class T> constexpr complex<T> operator-(complex<T> a, const complex<T> &b) { return a -= b; }
template <class T> constexpr complex<T> operator*(complex<T> a, const complex<T> &b) { return a *= b; }
template <class T> constexpr complex<T> operator/(complex<T> a, const complex<T> &b) { return a /= b; }
template <class T> constexpr complex<T> operator+(complex<T> a, T b) { return a += b; }
template <class T> constexpr complex<T> operator-(complex<T> a, T b) { return a -= b; }
template <class T> constexpr complex<T> operator*(complex<T> a, T b) { return a *= b; }
template <class T> constexpr complex<T> operator/(complex<T> a, T b) { return a /= b; }
template <class T> constexpr complex<T> operator+(T a, const complex<T> &b) { return complex<T>(a + b.real(), b.imag()); }
template <class T> constexpr complex<T> operator-(T a, const complex<T> &b) { return complex<T>(a - b.real(), -b.imag()); }
template <class T> constexpr complex<T> operator*(T a, const complex<T> &b) { return complex<T>(a * b.real(), a * b.imag()); }
template <class T> constexpr complex<T> operator/(T a, const complex<T> &b) { return complex<T>(a) / b; }
template <class T> constexpr complex<T> operator-(const complex<T> &a) { return complex<T>(-a.real(), -a.imag()); }
template <class T> constexpr complex<T> operator+(const complex<T> &a) { return a; }
template <class T> constexpr bool operator==(const complex<T> &a, const complex<T> &b) { return a.real() == b.real() && a.imag() == b.imag(); }
template <class T> constexpr bool operator!=(const complex<T> &a, const complex<T> &b) { return !(a == b); }
template <class T> constexpr T real(const complex<T> &a) { return a.real(); }
template <class T> constexpr T imag(const complex<T> &a) { return a.imag(); }
template <class T> constexpr T norm(const complex<T> &a) { return a.real() * a.real() + a.imag() * a.imag(); }
template <class T> constexpr complex<T> conj(const complex<T> &a) { return complex<T>(a.real(), -a.imag()); }
inline float abs(const complex<float> &a) { return ::sqrtf(a.real() * a.real() + a.imag() * a.imag()); }
inline double abs(const complex<double> &a) { return ::sqrt(a.real() * a.real() + a.imag() * a.imag()); }
}
)NFCXX"},
{"std::optional std::nullopt", R"NFCXX(namespace std {
// (for the types a kernel holds by value: no destructor is run for the value)
struct nullopt_t { constexpr explicit nullopt_t(int) {} };
constexpr nullopt_t nullopt{0};
template <class T> struct optional {
  T _v; bool _has;
  constexpr optional() : _v(), _has(false) {}
  constexpr optional(nullopt_t) : _v(), _has(false) {}
  constexpr optional(const T &v) : _v(v), _has(true) {}
  constexpr bool has_value() const { return _has; }
  constexpr explicit operator bool() const { return _has; }
  constexpr T &value() { return _v; }
  constexpr const T &value() const { return _v; }
  constexpr T &operator*() { return _v; }
  constexpr const T &operator*() const { return _v; }
  constexpr T *operator->() { return &_v; }
  constexpr const T *operator->() const { return &_v; }
  constexpr T value_or(const T &d) const { return _has ? _v : d; }
  constexpr void reset() { _has = false; }
  constexpr optional &operator=(const T &v) { _v = v; _has = true; return *this; }
  constexpr optional &operator=(nullopt_t) { _has = false; return *this; }
};
}
)NFCXX"},
{"std::vector", R"NFCXX(#ifdef __NFCXX_CPU__   // on the C library's heap, which a processor and a DSP have
namespace std {
template <class T> class vector {
  T *_b; unsigned long _n, _cap;
  void _room(unsigned long want) {
    if (want <= _cap) return;
    unsigned long c = _cap ? _cap * 2 : 4;
    if (c < want) c = want;
    T *nb = (T *)::malloc(c * sizeof(T));
    for (unsigned long i = 0; i < _n; i++) { new (nb + i) T(std::move(_b[i])); _b[i].~T(); }
    ::free(_b);
    _b = nb; _cap = c;
  }
public:
  typedef T value_type; typedef unsigned long size_type; typedef T *iterator; typedef const T *const_iterator; typedef T &reference; typedef const T &const_reference;
  vector() : _b(0), _n(0), _cap(0) {}
  explicit vector(unsigned long n) : _b(0), _n(0), _cap(0) { resize(n); }
  vector(unsigned long n, const T &v) : _b(0), _n(0), _cap(0) { resize(n, v); }
  vector(std::initializer_list<T> l) : _b(0), _n(0), _cap(0) { _room(l.size()); for (const T &v : l) push_back(v); }
  vector(const vector &o) : _b(0), _n(0), _cap(0) { _room(o._n); for (unsigned long i = 0; i < o._n; i++) push_back(o._b[i]); }
  vector(vector &&o) : _b(o._b), _n(o._n), _cap(o._cap) { o._b = 0; o._n = o._cap = 0; }
  ~vector() { clear(); ::free(_b); }
  vector &operator=(const vector &o) { if (this != &o) { clear(); _room(o._n); for (unsigned long i = 0; i < o._n; i++) push_back(o._b[i]); } return *this; }
  vector &operator=(vector &&o) { if (this != &o) { clear(); ::free(_b); _b = o._b; _n = o._n; _cap = o._cap; o._b = 0; o._n = o._cap = 0; } return *this; }
  unsigned long size() const { return _n; }
  unsigned long capacity() const { return _cap; }
  bool empty() const { return _n == 0; }
  T *data() { return _b; }
  const T *data() const { return _b; }
  T *begin() { return _b; }
  const T *begin() const { return _b; }
  T *end() { return _b + _n; }
  const T *end() const { return _b + _n; }
  T &operator[](unsigned long i) { return _b[i]; }
  const T &operator[](unsigned long i) const { return _b[i]; }
  T &at(unsigned long i) { return _b[i]; }
  const T &at(unsigned long i) const { return _b[i]; }
  T &front() { return _b[0]; }
  const T &front() const { return _b[0]; }
  T &back() { return _b[_n - 1]; }
  const T &back() const { return _b[_n - 1]; }
  void reserve(unsigned long n) { _room(n); }
  void clear() { for (unsigned long i = 0; i < _n; i++) _b[i].~T(); _n = 0; }
  void push_back(const T &v) { if (_n == _cap) { T copy(v); _room(_n + 1); new (_b + _n++) T(std::move(copy)); } else new (_b + _n++) T(v); }
  void push_back(T &&v) { if (_n == _cap) { T moved(std::move(v)); _room(_n + 1); new (_b + _n++) T(std::move(moved)); } else new (_b + _n++) T(std::move(v)); }
  template <class... A> T &emplace_back(A &&...a) { T made(std::forward<A>(a)...); _room(_n + 1); new (_b + _n) T(std::move(made)); return _b[_n++]; }
  void pop_back() { _b[--_n].~T(); }
  void resize(unsigned long n) { _room(n); while (_n > n) pop_back(); while (_n < n) new (_b + _n++) T(); }
  void resize(unsigned long n, const T &v) { _room(n); while (_n > n) pop_back(); while (_n < n) new (_b + _n++) T(v); }
  void assign(unsigned long n, const T &v) { clear(); resize(n, v); }
  T *insert(const T *pos, const T &v) {
    const unsigned long at = (unsigned long)(pos - _b);
    T copy(v);
    _room(_n + 1);
    if (at == _n) { new (_b + _n++) T(std::move(copy)); return _b + at; }
    new (_b + _n) T(std::move(_b[_n - 1]));
    for (unsigned long i = _n - 1; i > at; i--) _b[i] = std::move(_b[i - 1]);
    _b[at] = std::move(copy);
    _n++;
    return _b + at;
  }
  T *erase(const T *first, const T *last) {
    const unsigned long at = (unsigned long)(first - _b), cut = (unsigned long)(last - first);
    for (unsigned long i = at; i + cut < _n; i++) _b[i] = std::move(_b[i + cut]);
    for (unsigned long i = 0; i < cut; i++) pop_back();
    return _b + at;
  }
  T *erase(const T *pos) { return erase(pos, pos + 1); }
  void swap(vector &o) { T *b = _b; _b = o._b; o._b = b; unsigned long t = _n; _n = o._n; o._n = t; t = _cap; _cap = o._cap; o._cap = t; }
};
template <class T> bool operator==(const vector<T> &a, const vector<T> &b) { if (a.size() != b.size()) return false; for (unsigned long i = 0; i < a.size(); i++) if (!(a[i] == b[i])) return false; return true; }
template <class T> bool operator!=(const vector<T> &a, const vector<T> &b) { return !(a == b); }
}
#endif
)NFCXX"},
{"std::string std::to_string", R"NFCXX(#ifdef __NFCXX_CPU__   // on the C library's heap, which a processor and a DSP have
namespace std {
class string {
  char *_b; unsigned long _n, _cap;
  void _room(unsigned long want) {
    if (want < _cap) return;
    unsigned long c = _cap ? _cap * 2 : 16;
    if (c <= want) c = want + 1;
    char *nb = (char *)::malloc(c);
    for (unsigned long i = 0; i < _n; i++) nb[i] = _b[i];
    nb[_n] = 0;
    ::free(_b);
    _b = nb; _cap = c;
  }
public:
  static constexpr unsigned long npos = ~0ul;
  string() : _b(0), _n(0), _cap(0) { _room(0); }
  string(const char *s) : _b(0), _n(0), _cap(0) { _room(0); append(s); }
  string(const char *s, unsigned long n) : _b(0), _n(0), _cap(0) { _room(n); for (unsigned long i = 0; i < n; i++) _b[i] = s[i]; _n = n; _b[n] = 0; }
  string(unsigned long n, char c) : _b(0), _n(0), _cap(0) { _room(n); for (unsigned long i = 0; i < n; i++) _b[i] = c; _n = n; _b[n] = 0; }
  string(const string &o) : _b(0), _n(0), _cap(0) { _room(o._n); append(o); }
  string(string &&o) : _b(o._b), _n(o._n), _cap(o._cap) { o._b = 0; o._n = o._cap = 0; o._room(0); }
  ~string() { ::free(_b); }
  string &operator=(const string &o) { if (this != &o) { _n = 0; _b[0] = 0; append(o); } return *this; }
  string &operator=(const char *s) { _n = 0; _b[0] = 0; return append(s); }
  string &operator=(string &&o) { if (this != &o) { char *b = _b; _b = o._b; o._b = b; unsigned long t = _n; _n = o._n; o._n = t; t = _cap; _cap = o._cap; o._cap = t; } return *this; }
  unsigned long size() const { return _n; }
  unsigned long length() const { return _n; }
  bool empty() const { return _n == 0; }
  const char *c_str() const { return _b; }
  const char *data() const { return _b; }
  char *begin() { return _b; }
  const char *begin() const { return _b; }
  char *end() { return _b + _n; }
  const char *end() const { return _b + _n; }
  char &operator[](unsigned long i) { return _b[i]; }
  const char &operator[](unsigned long i) const { return _b[i]; }
  char &front() { return _b[0]; }
  char &back() { return _b[_n - 1]; }
  void clear() { _n = 0; _b[0] = 0; }
  void push_back(char c) { _room(_n + 1); _b[_n++] = c; _b[_n] = 0; }
  void pop_back() { _b[--_n] = 0; }
  string &append(const char *s) { unsigned long m = 0; while (s[m]) m++; _room(_n + m); for (unsigned long i = 0; i < m; i++) _b[_n + i] = s[i]; _n += m; _b[_n] = 0; return *this; }
  string &append(const string &o) { const unsigned long m = o._n; _room(_n + m); for (unsigned long i = 0; i < m; i++) _b[_n + i] = o._b[i]; _n += m; _b[_n] = 0; return *this; }
  string &operator+=(const char *s) { return append(s); }
  string &operator+=(const string &o) { return append(o); }
  string &operator+=(char c) { push_back(c); return *this; }
  int compare(const string &o) const { for (unsigned long i = 0;; i++) { const unsigned char x = (unsigned char)_b[i], y = (unsigned char)o._b[i]; if (i == _n || i == o._n) return _n < o._n ? -1 : _n > o._n ? 1 : 0; if (x != y) return x < y ? -1 : 1; } }
  unsigned long find(char c, unsigned long from = 0) const { for (unsigned long i = from; i < _n; i++) if (_b[i] == c) return i; return npos; }
  unsigned long find(const char *s, unsigned long from = 0) const {
    unsigned long m = 0; while (s[m]) m++;
    for (unsigned long i = from; i + m <= _n; i++) { unsigned long j = 0; while (j < m && _b[i + j] == s[j]) j++; if (j == m) return i; }
    return npos;
  }
  string substr(unsigned long pos = 0, unsigned long n = npos) const { if (pos > _n) pos = _n; if (n > _n - pos) n = _n - pos; return string(_b + pos, n); }
};
inline string operator+(const string &a, const string &b) { string r(a); r += b; return r; }
inline string operator+(const string &a, const char *b) { string r(a); r += b; return r; }
inline string operator+(const char *a, const string &b) { string r(a); r += b; return r; }
inline string operator+(const string &a, char b) { string r(a); r += b; return r; }
inline bool operator==(const string &a, const string &b) { return a.compare(b) == 0; }
inline bool operator!=(const string &a, const string &b) { return a.compare(b) != 0; }
inline bool operator<(const string &a, const string &b) { return a.compare(b) < 0; }
inline bool operator==(const string &a, const char *b) { return a.compare(string(b)) == 0; }
inline bool operator!=(const string &a, const char *b) { return a.compare(string(b)) != 0; }
inline string to_string(long long v) {
  char t[24]; int n = 0;
  unsigned long long u = v < 0 ? 0ull - (unsigned long long)v : (unsigned long long)v;
  do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u);
  string r;
  if (v < 0) r.push_back('-');
  while (n) r.push_back(t[--n]);
  return r;
}
inline string to_string(int v) { return to_string((long long)v); }
inline string to_string(long v) { return to_string((long long)v); }
inline string to_string(unsigned v) { return to_string((long long)v); }
}
#endif
)NFCXX"},
{"std::unique_ptr std::make_unique", R"NFCXX(#ifdef __NFCXX_CPU__   // on the C library's heap, which a processor and a DSP have
namespace std {
template <class T> class unique_ptr {
  T *_p;
public:
  constexpr unique_ptr() : _p(0) {}
  explicit unique_ptr(T *p) : _p(p) {}
  unique_ptr(unique_ptr &&o) : _p(o._p) { o._p = 0; }
  unique_ptr(const unique_ptr &) = delete;
  ~unique_ptr() { delete _p; }
  unique_ptr &operator=(unique_ptr &&o) { if (this != &o) { delete _p; _p = o._p; o._p = 0; } return *this; }
  unique_ptr &operator=(const unique_ptr &) = delete;
  T *get() const { return _p; }
  T &operator*() const { return *_p; }
  T *operator->() const { return _p; }
  explicit operator bool() const { return _p != 0; }
  T *release() { T *p = _p; _p = 0; return p; }
  void reset(T *p = 0) { delete _p; _p = p; }
};
template <class T, class... A> unique_ptr<T> make_unique(A &&...a) { return unique_ptr<T>(new T(std::forward<A>(a)...)); }
}
#endif
)NFCXX"},
{"std::bitset", R"NFCXX(namespace std {
template <unsigned long N> class bitset {
  unsigned long long _w[(N + 63) / 64 ? (N + 63) / 64 : 1];
  static constexpr unsigned long _words = (N + 63) / 64 ? (N + 63) / 64 : 1;
  constexpr void _trim() { if (N % 64) _w[_words - 1] &= ~0ull >> (64 - N % 64); }
public:
  constexpr bitset() : _w() {}
  constexpr bitset(unsigned long long v) : _w() { _w[0] = v; _trim(); }
  constexpr bool test(unsigned long i) const { return (_w[i / 64] >> (i % 64)) & 1; }
  constexpr bool operator[](unsigned long i) const { return test(i); }
  constexpr bitset &set(unsigned long i, bool v = true) { if (v) _w[i / 64] |= 1ull << (i % 64); else _w[i / 64] &= ~(1ull << (i % 64)); return *this; }
  constexpr bitset &set() { for (unsigned long k = 0; k < _words; k++) _w[k] = ~0ull; _trim(); return *this; }
  constexpr bitset &reset(unsigned long i) { return set(i, false); }
  constexpr bitset &reset() { for (unsigned long k = 0; k < _words; k++) _w[k] = 0; return *this; }
  constexpr bitset &flip(unsigned long i) { _w[i / 64] ^= 1ull << (i % 64); return *this; }
  constexpr bitset &flip() { for (unsigned long k = 0; k < _words; k++) _w[k] = ~_w[k]; _trim(); return *this; }
  constexpr unsigned long count() const { unsigned long n = 0; for (unsigned long k = 0; k < _words; k++) for (unsigned long long x = _w[k]; x; x &= x - 1) n++; return n; }
  constexpr unsigned long size() const { return N; }
  constexpr bool any() const { for (unsigned long k = 0; k < _words; k++) if (_w[k]) return true; return false; }
  constexpr bool none() const { return !any(); }
  constexpr bool all() const { return count() == N; }
  constexpr unsigned long to_ulong() const { return (unsigned long)_w[0]; }
  constexpr unsigned long long to_ullong() const { return _w[0]; }
  constexpr bitset &operator&=(const bitset &o) { for (unsigned long k = 0; k < _words; k++) _w[k] &= o._w[k]; return *this; }
  constexpr bitset &operator|=(const bitset &o) { for (unsigned long k = 0; k < _words; k++) _w[k] |= o._w[k]; return *this; }
  constexpr bitset &operator^=(const bitset &o) { for (unsigned long k = 0; k < _words; k++) _w[k] ^= o._w[k]; return *this; }
  constexpr bitset operator~() const { bitset r(*this); r.flip(); return r; }
  constexpr bool operator==(const bitset &o) const { for (unsigned long k = 0; k < _words; k++) if (_w[k] != o._w[k]) return false; return true; }
  constexpr bool operator!=(const bitset &o) const { return !(*this == o); }
};
template <unsigned long N> constexpr bitset<N> operator&(bitset<N> a, const bitset<N> &b) { return a &= b; }
template <unsigned long N> constexpr bitset<N> operator|(bitset<N> a, const bitset<N> &b) { return a |= b; }
template <unsigned long N> constexpr bitset<N> operator^(bitset<N> a, const bitset<N> &b) { return a ^= b; }
}
)NFCXX"},
{"std::span", R"NFCXX(namespace std {
template <class T> class span {
  T *_p; unsigned long _n;
public:
  typedef T element_type; typedef unsigned long size_type; typedef T *iterator;
  constexpr span() : _p(0), _n(0) {}
  constexpr span(T *p, unsigned long n) : _p(p), _n(n) {}
  constexpr span(T *first, T *last) : _p(first), _n((unsigned long)(last - first)) {}
  template <unsigned long N> constexpr span(T (&a)[N]) : _p(a), _n(N) {}
  template <class C, class = decltype(((C *)0)->data())> constexpr span(C &c) : _p(c.data()), _n(c.size()) {}
  constexpr T *data() const { return _p; }
  constexpr unsigned long size() const { return _n; }
  constexpr unsigned long size_bytes() const { return _n * sizeof(T); }
  constexpr bool empty() const { return _n == 0; }
  constexpr T &operator[](unsigned long i) const { return _p[i]; }
  constexpr T &front() const { return _p[0]; }
  constexpr T &back() const { return _p[_n - 1]; }
  constexpr T *begin() const { return _p; }
  constexpr T *end() const { return _p + _n; }
  constexpr span first(unsigned long n) const { return span(_p, n); }
  constexpr span last(unsigned long n) const { return span(_p + (_n - n), n); }
  constexpr span subspan(unsigned long at, unsigned long n = ~0ul) const { return span(_p + at, n == ~0ul ? _n - at : n); }
};
}
)NFCXX"},
