// nfcxx_kernel.h: what the C of tools/pathb-c-emit includes (NFCXX_CUDA_TARGET=cpu and hexagon, docs/notes/cuda-cpu.md): the
// types, the thread a kernel's code runs as, and the device functions of the CUDA flow (the __nfcxx_* names of cuda-rewrite's
// prelude) as nfc_* inline functions. lib/cuda/cpu/kernel_rt.c, the scheduler, includes it too.
//
// A CUDA thread is a fiber. It runs until it reaches a barrier (__syncthreads) or an operation of its warp (a shuffle, a vote, a
// tensor-core product), where it gives its words to the scheduler and waits for the other threads to get there.
#ifndef NFCXX_KERNEL_H
#define NFCXX_KERNEL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t i8;
typedef int16_t i16;
typedef int32_t i32;
typedef int64_t i64;
typedef float f32;
typedef double f64;
// memory as device code sees it: any type at any address
#define NFC_MEM(T) typedef T __attribute__((may_alias, aligned(1))) T##_m
NFC_MEM(u8); NFC_MEM(u16); NFC_MEM(u32); NFC_MEM(u64); NFC_MEM(i8); NFC_MEM(i16); NFC_MEM(i32); NFC_MEM(i64); NFC_MEM(f32); NFC_MEM(f64);
#define NFC_LD(T, p) (*(const T##_m *)(p))
#define NFC_ST(T, p, v) (*(T##_m *)(p) = (v))
#define NFC_LDV(T, p) (*(const volatile T##_m *)(p))
#define NFC_STV(T, p, v) (*(volatile T##_m *)(p) = (v))
// A pointer takes 8 bytes in memory on every target, as the host's structures have it. On a 32-bit target the high word is zero.
#define NFC_LDP(p) ((u8 *)(uintptr_t)NFC_LD(u64, p))
#define NFC_STP(p, v) NFC_ST(u64, p, (u64)(uintptr_t)(v))
#define NFC_INLINE static inline __attribute__((always_inline, unused))

struct nfc_warp;
typedef struct nfc_thr {
  u32 tid[3], ctaid[3], ntid[3], nctaid[3];
  u8 *shared;                // the block's __shared__ memory
  u32 dyn;                   // where its dynamic part starts
  u32 lane;                  // the thread's place in its warp
  const u8 *args;            // the kernel's arguments, packed as the module's table says
  struct nfc_warp *warp;
  u32 pub[8];                // what the thread gives at an operation of the warp
  u32 x_mask, x_n;           // the lanes it waits for, and how many words it gives
  u32 x_nz, x_group;         // after it: the lanes whose first word is not zero, and the lanes that took part
  u32 state;
  void *sp;                  // the fiber's stack pointer while it does not run
  void *rt;
} nfc_thr;
typedef struct nfc_warp {
  u32 snap[32][8];           // the words of the lanes at the operation that was last resolved
  nfc_thr *lane[32];
  u32 n;
} nfc_warp;

// kernel_rt.c
void nfc_rt_barrier(nfc_thr *T);
void nfc_rt_exchange(nfc_thr *T);
void nfc_rt_trap(nfc_thr *T);

// A module: its kernels, its variables in global memory, and its scheduler (kernel_rt.c is part of every module).
typedef struct { const char *name; void (*fn)(nfc_thr *); u32 args_size, shared_size, flags, stack, nparams; const u32 *params; } nfc_kernel;
typedef struct { const char *name; u32 off, size; } nfc_var;
struct nfc_launch;
// A kernel written by hand for the processor, which runs in place of the compiled kernel of that name (NFCXX_CUDA_NATIVE,
// docs/notes/cuda-cpu.md). block() does all threads of one block of a launch; 0 leaves that block to the compiled kernel.
// A kernel that names an amount of `vtcm` gets that much memory for the time of a launch (l->vtcm, at an address of that alignment
// up to 64 KB): on a Hexagon DSP it is in VTCM, where the vector unit's gathers work. When the DSP has none to give, the launch
// runs the compiled kernel. begin() is called once before the blocks of a launch, on a thread without the vector unit.
typedef struct nfc_native {
  const char *name;
  int (*block)(const struct nfc_launch *l, const u32 *block3);
  u32 vtcm;
  void (*begin)(const struct nfc_launch *l);
} nfc_native;
typedef struct nfc_launch {
  const nfc_kernel *k;
  u32 grid[3], block[3];
  const u8 *args;     // packed at the offsets of k->params
  u32 dyn_shared;     // bytes of dynamic shared memory
  const nfc_native *native;
  u8 *vtcm;           // the memory that the native kernel asked for
  u32 *by_hand;       // where the blocks that the native kernel did are counted, or null
  u32 worker;         // which of the threads that run the launch's blocks this is, from 0
} nfc_launch;
// where argument i of a launch is (k->params has the offset and the size of each)
#define NFC_ARG(l, i) ((l)->args + (l)->k->params[2 * (i)])
typedef struct {
  u32 magic, nkernels;
  const nfc_kernel *kernels;
  u32 nvars;
  const nfc_var *vars;
  u8 *globals;
  u32 globals_size;
  // The memory one worker needs for a launch, and blocks [first, last) of it on the calling thread, in the grid's order (x first).
  // The result is not zero when a thread trapped or the threads of a block waited for each other without end.
  size_t (*work_size)(const nfc_launch *l);
  int (*run_blocks)(const nfc_launch *l, u64 first, u64 last, void *work);
} nfc_module;
#define NFC_MAGIC 0x4b43464eu   // "NFCK"
// A module's table: the symbol nfc_module_table of its shared object. Where modules are linked into one program (-DNFC_TABLE=static,
// the Hexagon target) the section nfc_modules has a pointer to each.
#ifndef NFC_TABLE
#define NFC_TABLE __attribute__((visibility("default")))
#endif
// A file of kernels written by hand names them once: NFC_NATIVES({"kernel", block_function}, ...). A shared object gives the list
// as its symbol nfc_natives; in one program (the Hexagon target) the section nfc_native_lists has a pointer to each list.
#define NFC_NATIVES(...) \
  static const nfc_native nfc_natives_list[] = {__VA_ARGS__, {0, 0, 0, 0}}; \
  static const nfc_native *const nfc_natives_ref __attribute__((section("nfc_native_lists"), used)) = nfc_natives_list; \
  NFC_TABLE const nfc_native *const nfc_natives __attribute__((unused)) = nfc_natives_list
enum { NFC_K_SYNC = 1, NFC_K_DYN = 2 };   // the kernel waits somewhere (it needs fibers); it has dynamic shared memory

NFC_INLINE u32 nfc_float_bits(nfc_thr *T, f32 x) { (void)T; union { f32 f; u32 u; } v; v.f = x; return v.u; }
NFC_INLINE f32 nfc_bits_float(nfc_thr *T, u32 x) { (void)T; union { f32 f; u32 u; } v; v.u = x; return v.f; }
NFC_INLINE f32 nfc_f32_of(u32 x) { union { f32 f; u32 u; } v; v.u = x; return v.f; }
NFC_INLINE u32 nfc_u32_of(f32 x) { union { f32 f; u32 u; } v; v.f = x; return v.u; }
NFC_INLINE f64 nfc_f64_of(u64 x) { union { f64 f; u64 u; } v; v.u = x; return v.f; }
NFC_INLINE u64 nfc_u64_of(f64 x) { union { f64 f; u64 u; } v; v.f = x; return v.u; }

// ---- the thread
NFC_INLINE u32 nfc_tid_x(nfc_thr *T) { return T->tid[0]; }
NFC_INLINE u32 nfc_tid_y(nfc_thr *T) { return T->tid[1]; }
NFC_INLINE u32 nfc_tid_z(nfc_thr *T) { return T->tid[2]; }
NFC_INLINE u32 nfc_ctaid_x(nfc_thr *T) { return T->ctaid[0]; }
NFC_INLINE u32 nfc_ctaid_y(nfc_thr *T) { return T->ctaid[1]; }
NFC_INLINE u32 nfc_ctaid_z(nfc_thr *T) { return T->ctaid[2]; }
NFC_INLINE u32 nfc_ntid_x(nfc_thr *T) { return T->ntid[0]; }
NFC_INLINE u32 nfc_ntid_y(nfc_thr *T) { return T->ntid[1]; }
NFC_INLINE u32 nfc_ntid_z(nfc_thr *T) { return T->ntid[2]; }
NFC_INLINE u32 nfc_nctaid_x(nfc_thr *T) { return T->nctaid[0]; }
NFC_INLINE u32 nfc_nctaid_y(nfc_thr *T) { return T->nctaid[1]; }
NFC_INLINE u32 nfc_nctaid_z(nfc_thr *T) { return T->nctaid[2]; }
NFC_INLINE u8 *nfc_dynshared_addr(nfc_thr *T) { return T->shared + T->dyn; }
NFC_INLINE u32 nfc_cvta_generic_to_shared(nfc_thr *T, const void *p) { return (u32)((const u8 *)p - T->shared); }

// ---- barriers
NFC_INLINE void nfc_syncthreads(nfc_thr *T) { T->pub[0] = 0; nfc_rt_barrier(T); }
NFC_INLINE i32 nfc_syncthreads_count(nfc_thr *T, i32 p) { T->pub[0] = p != 0; nfc_rt_barrier(T); return (i32)T->x_nz; }
NFC_INLINE i32 nfc_syncthreads_or(nfc_thr *T, i32 p) { return nfc_syncthreads_count(T, p) != 0; }
NFC_INLINE i32 nfc_syncthreads_and(nfc_thr *T, i32 p) { return nfc_syncthreads_count(T, !p) == 0; }
NFC_INLINE void nfc_threadfence(nfc_thr *T) { (void)T; __atomic_thread_fence(__ATOMIC_SEQ_CST); }
NFC_INLINE void nfc_threadfence_block(nfc_thr *T) { (void)T; }
NFC_INLINE void nfc_threadfence_system(nfc_thr *T) { nfc_threadfence(T); }

// ---- the warp. An operation gives n words and waits for the lanes of its mask; then snap has every lane's words.
NFC_INLINE void nfc_x(nfc_thr *T, u32 mask, u32 n) { T->x_mask = mask; T->x_n = n; nfc_rt_exchange(T); }
NFC_INLINE void nfc_syncwarp(nfc_thr *T, u32 mask) { nfc_x(T, mask, 0); }
#define NFC_SNAP(T, l) ((T)->warp->snap[(l) & 31u])
// shfl.sync: b is the lane, the distance or the mask of bits; c has the last lane of the thread's segment in its low five bits and
// the bits of a lane that name the segment in bits 8 to 12 (31 and 0 for the whole warp; an `up` has the first lane there).
enum { NFC_SHFL_IDX, NFC_SHFL_XOR, NFC_SHFL_UP, NFC_SHFL_DOWN };
NFC_INLINE u32 nfc_shfl(nfc_thr *T, int kind, u32 mask, u32 v, u32 b, u32 c) {
  T->pub[0] = v;
  nfc_x(T, mask, 1);
  const u32 lane = T->lane, bval = b & 31u, seg = (c >> 8) & 31u, maxl = (lane & seg) | (c & 31u & ~seg), minl = lane & seg;
  u32 j;
  bool p;
  switch (kind) {
    case NFC_SHFL_UP: j = lane - bval; p = (i32)j >= (i32)maxl; break;
    case NFC_SHFL_DOWN: j = lane + bval; p = j <= maxl; break;
    case NFC_SHFL_XOR: j = lane ^ bval; p = j <= maxl; break;
    default: j = minl | (bval & ~seg); p = j <= maxl; break;
  }
  return p ? NFC_SNAP(T, j)[0] : v;
}
NFC_INLINE u32 nfc_ballot_sync(nfc_thr *T, u32 mask, bool p) { T->pub[0] = p; nfc_x(T, mask, 1); return T->x_nz & mask; }
NFC_INLINE u32 nfc_any_sync(nfc_thr *T, u32 mask, bool p) { return nfc_ballot_sync(T, mask, p) != 0; }
NFC_INLINE u32 nfc_all_sync(nfc_thr *T, u32 mask, bool p) { T->pub[0] = !p; nfc_x(T, mask, 1); return (T->x_nz & mask) == 0; }
NFC_INLINE u32 nfc_match_any_sync(nfc_thr *T, u32 mask, u32 v) {
  T->pub[0] = v;
  nfc_x(T, mask, 1);
  u32 r = 0;
  for (u32 l = 0; l < 32; l++) if ((T->x_group >> l & 1) && NFC_SNAP(T, l)[0] == v) r |= 1u << l;
  return r & mask;
}
#define NFC_REDUCE(name, TY, get, op) \
  NFC_INLINE TY nfc_reduce_##name(nfc_thr *T, u32 mask, TY v) { \
    T->pub[0] = (u32)v; \
    nfc_x(T, mask, 1); \
    TY r = v; \
    for (u32 l = 0; l < 32; l++) if ((T->x_group >> l & 1) && l != T->lane) { const TY o = get(NFC_SNAP(T, l)[0]); r = op; } \
    return r; \
  }
NFC_REDUCE(add_u, u32, (u32), r + o) NFC_REDUCE(add_i, i32, (i32), (i32)((u32)r + (u32)o))
NFC_REDUCE(max_u, u32, (u32), o > r ? o : r) NFC_REDUCE(max_i, i32, (i32), o > r ? o : r)
NFC_REDUCE(min_u, u32, (u32), o < r ? o : r) NFC_REDUCE(min_i, i32, (i32), o < r ? o : r)
NFC_REDUCE(and_u, u32, (u32), r & o) NFC_REDUCE(or_u, u32, (u32), r | o) NFC_REDUCE(xor_u, u32, (u32), r ^ o)

// ---- integers
NFC_INLINE u32 nfc_umulhi(nfc_thr *T, u32 a, u32 b) { (void)T; return (u32)(((u64)a * b) >> 32); }
NFC_INLINE i32 nfc_popc(nfc_thr *T, u32 a) { (void)T; return __builtin_popcount(a); }
NFC_INLINE i32 nfc_clz(nfc_thr *T, u32 a) { (void)T; return a ? __builtin_clz(a) : 32; }
NFC_INLINE u32 nfc_bfind_shiftamt(nfc_thr *T, u32 a) { (void)T; return a ? (u32)__builtin_clz(a) : 0xffffffffu; }
NFC_INLINE u32 nfc_brev(nfc_thr *T, u32 a) {
  (void)T;
  a = (a >> 1 & 0x55555555u) | (a & 0x55555555u) << 1;
  a = (a >> 2 & 0x33333333u) | (a & 0x33333333u) << 2;
  a = (a >> 4 & 0x0f0f0f0fu) | (a & 0x0f0f0f0fu) << 4;
  return __builtin_bswap32(a);
}
NFC_INLINE u32 nfc_byte_perm(nfc_thr *T, u32 a, u32 b, u32 s) {
  (void)T;
  u32 r = 0;
  for (int i = 0; i < 4; i++) {
    const u32 k = (s >> (4 * i)) & 7u, w = k < 4u ? a : b;
    r |= ((w >> ((k & 3u) * 8u)) & 255u) << (8 * i);
  }
  return r;
}
NFC_INLINE i32 nfc_dp4a(nfc_thr *T, i32 a, i32 b, i32 c) {
  (void)T;
  for (int i = 0; i < 4; i++) c += (i32)(i8)(a >> (8 * i)) * (i32)(i8)(b >> (8 * i));
  return c;
}
// division and shifts where C leaves the result open: a GPU gives some value and goes on
NFC_INLINE i32 nfc_sdiv32(i32 a, i32 b) { return b == 0 ? -1 : b == -1 ? (i32)(0u - (u32)a) : a / b; }
NFC_INLINE i32 nfc_srem32(i32 a, i32 b) { return b == 0 ? a : b == -1 ? 0 : a % b; }
NFC_INLINE u32 nfc_udiv32(u32 a, u32 b) { return b == 0 ? 0xffffffffu : a / b; }
NFC_INLINE u32 nfc_urem32(u32 a, u32 b) { return b == 0 ? a : a % b; }
NFC_INLINE i64 nfc_sdiv64(i64 a, i64 b) { return b == 0 ? -1 : b == -1 ? (i64)(0ull - (u64)a) : a / b; }
NFC_INLINE i64 nfc_srem64(i64 a, i64 b) { return b == 0 ? a : b == -1 ? 0 : a % b; }
NFC_INLINE u64 nfc_udiv64(u64 a, u64 b) { return b == 0 ? ~0ull : a / b; }
NFC_INLINE u64 nfc_urem64(u64 a, u64 b) { return b == 0 ? a : a % b; }
// a float to an integer as cvt.rzi does it: saturating, a NaN gives 0 (64 bits: the smallest value)
NFC_INLINE i32 nfc_f2i32(f64 x) { return x != x ? 0 : x <= -2147483648.0 ? (-2147483647 - 1) : x >= 2147483647.0 ? 2147483647 : (i32)x; }
NFC_INLINE u32 nfc_f2u32(f64 x) { return !(x > 0.0) ? 0u : x >= 4294967295.0 ? 0xffffffffu : (u32)x; }
NFC_INLINE i64 nfc_f2i64(f64 x) { return !(x > -9223372036854775808.0) ? (i64)0x8000000000000000ull : x >= 9223372036854775808.0 ? (i64)0x7fffffffffffffffull : (i64)x; }
NFC_INLINE u64 nfc_f2u64(f64 x) { return x != x ? 0x8000000000000000ull : x <= 0.0 ? 0ull : x >= 18446744073709551616.0 ? ~0ull : (u64)x; }

// ---- floats. The unit is compiled without contraction, so a sum or a product is rounded once.
#define NFC_F1(name, expr) NFC_INLINE f32 nfc_##name(nfc_thr *T, f32 a) { (void)T; return expr; }
#define NFC_F2(name, expr) NFC_INLINE f32 nfc_##name(nfc_thr *T, f32 a, f32 b) { (void)T; return expr; }
NFC_F1(fabsf, __builtin_fabsf(a)) NFC_F1(floorf, __builtin_floorf(a)) NFC_F1(ceilf, __builtin_ceilf(a)) NFC_F1(truncf, __builtin_truncf(a))
NFC_F1(rintf, __builtin_rintf(a)) NFC_F1(sqrtf, __builtin_sqrtf(a)) NFC_F1(fsqrt_rn, __builtin_sqrtf(a)) NFC_F1(rsqrtf, 1.0f / __builtin_sqrtf(a))
NFC_F1(frcp_rn, 1.0f / a) NFC_F1(log2f, __builtin_log2f(a)) NFC_F1(logf, __builtin_logf(a)) NFC_F1(expf, __builtin_expf(a))
NFC_F1(exp2_approx, __builtin_exp2f(a)) NFC_F1(sin_approx, __builtin_sinf(a)) NFC_F1(cos_approx, __builtin_cosf(a)) NFC_F1(tanh_approx, __builtin_tanhf(a))
NFC_F1(saturatef, a != a ? 0.0f : a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a)
NFC_F2(fmaxf, __builtin_fmaxf(a, b)) NFC_F2(fminf, __builtin_fminf(a, b)) NFC_F2(fdividef, a / b)
NFC_F2(fadd_rn, a + b) NFC_F2(fsub_rn, a - b) NFC_F2(fmul_rn, a * b) NFC_F2(fdiv_rn, a / b)
NFC_INLINE f32 nfc_fmaf(nfc_thr *T, f32 a, f32 b, f32 c) { (void)T; return __builtin_fmaf(a, b, c); }
NFC_INLINE f32 nfc_ffma_rn(nfc_thr *T, f32 a, f32 b, f32 c) { (void)T; return __builtin_fmaf(a, b, c); }
NFC_INLINE f64 nfc_sqrt(nfc_thr *T, f64 a) { (void)T; return __builtin_sqrt(a); }
NFC_INLINE u32 nfc_rmi_u32(nfc_thr *T, f32 a) { (void)T; return nfc_f2u32((f64)__builtin_floorf(a)); }
NFC_INLINE i32 nfc_rni_s32(nfc_thr *T, f32 a) { (void)T; return nfc_f2i32((f64)__builtin_rintf(a)); }
// Directed rounding: the nearest float f of the exact value d + e (d the nearest double), moved down where it is above.
NFC_INLINE f32 nfc_next_down(f32 x) { const i32 i = (i32)nfc_u32_of(x); return x == 0.0f ? nfc_f32_of(0x80000001u) : nfc_f32_of((u32)(i > 0 ? i - 1 : i + 1)); }
NFC_INLINE f32 nfc_round_down(f64 d, f64 e) {
  const f32 f = (f32)d;
  if (f != f || __builtin_isinf(f)) return __builtin_isinf(d) || f != f || f < 0.0f ? f : nfc_next_down(f);
  return (f64)f > d || ((f64)f == d && e < 0.0) ? nfc_next_down(f) : f;
}
NFC_INLINE f32 nfc_ffma_rm(nfc_thr *T, f32 a, f32 b, f32 c) {
  (void)T;
  const f64 p = (f64)a * (f64)b, d = p + (f64)c;
  const bool o = __builtin_fabs(p) >= __builtin_fabs((f64)c);
  const f64 g = o ? p : (f64)c, s = o ? (f64)c : p, e = s - (d - g);
  return nfc_round_down(d, e);
}
NFC_INLINE f32 nfc_fadd_rm(nfc_thr *T, f32 a, f32 b) {   // the double's sum d and what it lacks, e
  (void)T;
  const f64 x = a, y = b, d = x + y, t = d - x, e = (x - (d - t)) + (y - t);
  return nfc_round_down(d, e);
}
NFC_INLINE f32 nfc_fsub_rm(nfc_thr *T, f32 a, f32 b) { return nfc_fadd_rm(T, a, -b); }
NFC_INLINE f32 nfc_fadd_rp(nfc_thr *T, f32 a, f32 b) { return -nfc_fadd_rm(T, -a, -b); }
NFC_INLINE f32 nfc_fsub_rp(nfc_thr *T, f32 a, f32 b) { return -nfc_fadd_rm(T, -a, b); }
NFC_INLINE f32 nfc_fsqrt_rm(nfc_thr *T, f32 x) { (void)T; const f32 s = __builtin_sqrtf(x); return (f64)s * (f64)s > (f64)x ? nfc_next_down(s) : s; }
NFC_INLINE f32 nfc_fsqrt_rp(nfc_thr *T, f32 x) { (void)T; const f32 s = __builtin_sqrtf(x); return (f64)s * (f64)s < (f64)x ? -nfc_next_down(-s) : s; }

// ---- halves, as their bits. All in floats and integers (a DSP has slow doubles). A half is a float exactly, and so is the product
// of two. Their sum is too when the exponents are near; when they are far, the small one is below a quarter of the result's last
// place and the nearest half is the same whether the sum is rounded to a float first or not. So each is rounded once.
NFC_INLINE f32 nfc_h2f(nfc_thr *T, u16 h) {
  (void)T;
  const u32 s = (u32)(h & 0x8000u) << 16, e = (h >> 10) & 31u;
  u32 m = h & 0x3ffu;
  if (e == 31) return nfc_f32_of(s | 0x7f800000u | (m << 13));
  if (e) return nfc_f32_of(s | ((e + 112u) << 23) | (m << 13));
  if (!m) return nfc_f32_of(s);
  const u32 sh = (u32)__builtin_clz(m) - 21u;
  m <<= sh;
  return nfc_f32_of(s | ((113u - sh) << 23) | ((m & 0x3ffu) << 13));
}
NFC_INLINE u16 nfc_f2h_rn(nfc_thr *T, f32 x) {   // to the nearest, ties to even
  (void)T;
  const u32 b = nfc_u32_of(x), a = b & 0x7fffffffu;
  const u32 s = b >> 16 & 0x8000u;
  if (a >= 0x7f800000u) return (u16)(s | 0x7c00u | (a > 0x7f800000u ? 0x200u | (a >> 13 & 0x3ffu) : 0u));
  const int e = (int)(a >> 23) - 127;
  if (e < -25) return (u16)s;
  if (e > 15) return (u16)(s | 0x7c00u);
  const u32 mant = (a & 0x7fffffu) | 0x800000u;
  const int sh = e < -14 ? -1 - e : 13;
  u32 r = e < -14 ? mant >> sh : ((u32)(e + 15) << 10) | (mant >> 13 & 0x3ffu);
  const u32 rem = mant & ((1u << sh) - 1), half = 1u << (sh - 1);
  if (rem > half || (rem == half && (r & 1u))) r++;
  return (u16)(s | r);
}
#define NFC_HF(h) nfc_h2f(0, (u16)(h))
#define NFC_H2(name, expr) NFC_INLINE u16 nfc_##name(nfc_thr *T, u16 a, u16 b) { return expr; }
NFC_H2(hadd, nfc_f2h_rn(T, NFC_HF(a) + NFC_HF(b))) NFC_H2(hsub, nfc_f2h_rn(T, NFC_HF(a) - NFC_HF(b)))
NFC_H2(hmul, nfc_f2h_rn(T, NFC_HF(a) * NFC_HF(b))) NFC_H2(hmul_rn, nfc_f2h_rn(T, NFC_HF(a) * NFC_HF(b)))
NFC_H2(hmax, ((void)T, NFC_HF(a) >= NFC_HF(b) || NFC_HF(b) != NFC_HF(b) ? a : b)) NFC_H2(hmin, ((void)T, NFC_HF(a) <= NFC_HF(b) || NFC_HF(b) != NFC_HF(b) ? a : b))
// (the float's fused product and sum is rounded before the half: twice, where the exact value needs more than 24 bits)
NFC_INLINE u16 nfc_hfma_rn(nfc_thr *T, u16 a, u16 b, u16 c) { return nfc_f2h_rn(T, __builtin_fmaf(NFC_HF(a), NFC_HF(b), NFC_HF(c))); }
#define NFC_HC(name, op) NFC_INLINE bool nfc_##name(nfc_thr *T, u16 a, u16 b) { (void)T; return NFC_HF(a) op NFC_HF(b); }
NFC_HC(hgt, >) NFC_HC(hlt, <) NFC_HC(hge, >=) NFC_HC(hle, <=) NFC_HC(heq, ==)
NFC_INLINE bool nfc_hne(nfc_thr *T, u16 a, u16 b) { (void)T; return NFC_HF(a) < NFC_HF(b) || NFC_HF(a) > NFC_HF(b); }
// two halves in a word
NFC_INLINE u32 nfc_h2neg(nfc_thr *T, u32 a) { (void)T; return a ^ 0x80008000u; }
NFC_INLINE u32 nfc_h2abs(nfc_thr *T, u32 a) { (void)T; return a & 0x7fff7fffu; }
NFC_INLINE u32 nfc_h2pack(nfc_thr *T, u16 a, u16 b) { (void)T; return (u32)a | (u32)b << 16; }
NFC_INLINE u16 nfc_h2lane0(nfc_thr *T, u32 a) { (void)T; return (u16)a; }
NFC_INLINE u16 nfc_h2lane1(nfc_thr *T, u32 a) { (void)T; return (u16)(a >> 16); }
NFC_INLINE u32 nfc_f22h2_rn(nfc_thr *T, f32 a, f32 b) { return (u32)nfc_f2h_rn(T, a) | (u32)nfc_f2h_rn(T, b) << 16; }
#define NFC_H22(name, f) NFC_INLINE u32 nfc_##name(nfc_thr *T, u32 a, u32 b) { return (u32)f(T, (u16)a, (u16)b) | (u32)f(T, (u16)(a >> 16), (u16)(b >> 16)) << 16; }
NFC_H22(h2add, nfc_hadd) NFC_H22(h2sub, nfc_hsub) NFC_H22(h2mul, nfc_hmul) NFC_H22(h2max, nfc_hmax) NFC_H22(h2min, nfc_hmin)
NFC_INLINE u32 nfc_h2fma_rn(nfc_thr *T, u32 a, u32 b, u32 c) {
  return (u32)nfc_hfma_rn(T, (u16)a, (u16)b, (u16)c) | (u32)nfc_hfma_rn(T, (u16)(a >> 16), (u16)(b >> 16), (u16)(c >> 16)) << 16;
}
#define NFC_HM(name, f) NFC_INLINE u32 nfc_##name(nfc_thr *T, u32 a, u32 b) { return (f(T, (u16)a, (u16)b) ? 0xffffu : 0u) | (f(T, (u16)(a >> 16), (u16)(b >> 16)) ? 0xffff0000u : 0u); }
NFC_HM(hgt2_mask, nfc_hgt) NFC_HM(hlt2_mask, nfc_hlt) NFC_HM(hge2_mask, nfc_hge) NFC_HM(hle2_mask, nfc_hle) NFC_HM(heq2_mask, nfc_heq)
NFC_INLINE u32 nfc_ex2_h2(u32 a) { return (u32)nfc_f2h_rn(0, __builtin_exp2f(NFC_HF(a))) | (u32)nfc_f2h_rn(0, __builtin_exp2f(NFC_HF(a >> 16))) << 16; }

// ---- atomics: the old value
#define NFC_ATOMIC(sfx, TY, UT) \
  NFC_INLINE TY nfc_atomic_add_##sfx(nfc_thr *T, void *p, TY v) { (void)T; return (TY)__atomic_fetch_add((UT *)p, (UT)v, __ATOMIC_RELAXED); } \
  NFC_INLINE TY nfc_atomic_and_##sfx(nfc_thr *T, void *p, TY v) { (void)T; return (TY)__atomic_fetch_and((UT *)p, (UT)v, __ATOMIC_RELAXED); } \
  NFC_INLINE TY nfc_atomic_or_##sfx(nfc_thr *T, void *p, TY v) { (void)T; return (TY)__atomic_fetch_or((UT *)p, (UT)v, __ATOMIC_RELAXED); } \
  NFC_INLINE TY nfc_atomic_xor_##sfx(nfc_thr *T, void *p, TY v) { (void)T; return (TY)__atomic_fetch_xor((UT *)p, (UT)v, __ATOMIC_RELAXED); } \
  NFC_INLINE TY nfc_atomic_exch_##sfx(nfc_thr *T, void *p, TY v) { (void)T; return (TY)__atomic_exchange_n((UT *)p, (UT)v, __ATOMIC_RELAXED); } \
  NFC_INLINE TY nfc_atomic_cas_##sfx(nfc_thr *T, void *p, TY c, TY v) { \
    (void)T; UT e = (UT)c; __atomic_compare_exchange_n((UT *)p, &e, (UT)v, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED); return (TY)e; } \
  NFC_INLINE TY nfc_atomic_max_##sfx(nfc_thr *T, void *p, TY v) { \
    (void)T; UT o = __atomic_load_n((UT *)p, __ATOMIC_RELAXED); \
    while ((TY)o < v && !__atomic_compare_exchange_n((UT *)p, &o, (UT)v, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {} return (TY)o; } \
  NFC_INLINE TY nfc_atomic_min_##sfx(nfc_thr *T, void *p, TY v) { \
    (void)T; UT o = __atomic_load_n((UT *)p, __ATOMIC_RELAXED); \
    while ((TY)o > v && !__atomic_compare_exchange_n((UT *)p, &o, (UT)v, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {} return (TY)o; }
NFC_ATOMIC(i, i32, u32) NFC_ATOMIC(u, u32, u32) NFC_ATOMIC(l, i64, u64) NFC_ATOMIC(ul, u64, u64)
NFC_INLINE f32 nfc_atomic_add_f(nfc_thr *T, void *p, f32 v) {
  (void)T;
  u32 o = __atomic_load_n((u32 *)p, __ATOMIC_RELAXED);
  while (!__atomic_compare_exchange_n((u32 *)p, &o, nfc_u32_of(nfc_f32_of(o) + v), 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
  return nfc_f32_of(o);
}
NFC_INLINE f32 nfc_atomic_exch_f(nfc_thr *T, void *p, f32 v) { (void)T; return nfc_f32_of(__atomic_exchange_n((u32 *)p, nfc_u32_of(v), __ATOMIC_RELAXED)); }

// ---- tensor-core products (mma.sync m16n8k8 and m16n8k16, halves to floats). Lane 4g + t has A's rows g and g + 8 at columns
// 2t, 2t + 1 (and those + 8), B's column g at rows 2t, 2t + 1 (and those + 8), and the product's rows g and g + 8 at columns 2t, 2t + 1.
NFC_INLINE f32 nfc_dot2(u32 a, u32 b, f32 c) {
  return nfc_h2f(0, (u16)a) * nfc_h2f(0, (u16)b) + nfc_h2f(0, (u16)(a >> 16)) * nfc_h2f(0, (u16)(b >> 16)) + c;
}
NFC_INLINE void nfc_mma_sum(nfc_thr *T, f32 *d, int a0, int b0) {
  const u32 l = T->lane & ~3u, t = 8u * (T->lane & 3u);
  for (u32 s = 0; s < 4; s++) {
    const u32 *x = NFC_SNAP(T, l + s), p = NFC_SNAP(T, t + s)[b0], q = NFC_SNAP(T, t + 4 + s)[b0];
    d[0] = nfc_dot2(x[a0], p, d[0]); d[1] = nfc_dot2(x[a0], q, d[1]); d[2] = nfc_dot2(x[a0 + 1], p, d[2]); d[3] = nfc_dot2(x[a0 + 1], q, d[3]);
  }
}
NFC_INLINE void nfc_mma8(nfc_thr *T, f32 *d, u32 a0, u32 a1, u32 b, f32 c) {
  T->pub[0] = a0; T->pub[1] = a1; T->pub[4] = b;
  nfc_x(T, 0xffffffffu, 5);
  f32 r[4] = {0, 0, 0, 0};
  nfc_mma_sum(T, r, 0, 4);
  for (int i = 0; i < 4; i++) d[i] = r[i] + c;
}
NFC_INLINE void nfc_mma16(nfc_thr *T, f32 *d, u32 a0, u32 a1, u32 a2, u32 a3, u32 b0, u32 b1, f32 c) {
  T->pub[0] = a0; T->pub[1] = a1; T->pub[2] = a2; T->pub[3] = a3; T->pub[4] = b0; T->pub[5] = b1;
  nfc_x(T, 0xffffffffu, 6);
  f32 r[4] = {0, 0, 0, 0}, q[4] = {0, 0, 0, 0};
  nfc_mma_sum(T, r, 0, 4);
  nfc_mma_sum(T, q, 2, 5);
  for (int i = 0; i < 4; i++) d[i] = r[i] + q[i] + c;
}
#endif
