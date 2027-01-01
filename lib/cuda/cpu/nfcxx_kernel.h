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
// Memory as device code sees it: any type at any address. Where a load of an address that is not the type's multiple is an error
// and the compiler would read byte by byte instead (a DSP), device code's addresses are taken for aligned, which a GPU demands
// of them as well; -DNFC_MEM_ALIGNED=0 has the bytes.
#ifndef NFC_MEM_ALIGNED
#ifdef __hexagon__
#define NFC_MEM_ALIGNED 1
#else
#define NFC_MEM_ALIGNED 0
#endif
#endif
#if NFC_MEM_ALIGNED
#define NFC_MEM(T) typedef T __attribute__((may_alias)) T##_m
#else
#define NFC_MEM(T) typedef T __attribute__((may_alias, aligned(1))) T##_m
#endif
NFC_MEM(u8); NFC_MEM(u16); NFC_MEM(u32); NFC_MEM(u64); NFC_MEM(i8); NFC_MEM(i16); NFC_MEM(i32); NFC_MEM(i64); NFC_MEM(f32); NFC_MEM(f64);
#define NFC_LD(T, p) (*(const T##_m *)(p))
#define NFC_ST(T, p, v) (*(T##_m *)(p) = (v))
#define NFC_LDV(T, p) (*(const volatile T##_m *)(p))
#define NFC_STV(T, p, v) (*(volatile T##_m *)(p) = (v))
// A pointer takes 8 bytes in memory on every target, as the host's structures have it. On a 32-bit target the high word is zero.
#define NFC_LDP(p) ((u8 *)(uintptr_t)NFC_LD(u64, p))
#define NFC_STP(p, v) NFC_ST(u64, p, (u64)(uintptr_t)(v))
#define NFC_INLINE static inline __attribute__((always_inline, unused))

// A thread and its warp. What an operation of the warp touches comes first and close together: on a DSP every lane's switch
// was a few lines of the cache more, and four workers' lanes did not fit it.
struct nfc_warp;
typedef struct nfc_thr {
  u32 lane;                  // the thread's place in its warp
  struct nfc_warp *warp;
  void *rt;
  void *sp;                  // the fiber's stack pointer while it does not run
  u32 state;
  u32 x_mask, x_n;           // the lanes it waits for, and how many words it gives
  u32 x_nz, x_group;         // after it: the lanes whose first word is not zero, and the lanes that took part
  u32 pub[12];               // what the thread gives at an operation of the warp
  u32 tid[3], ctaid[3], ntid[3], nctaid[3];
  u8 *shared;                // the block's __shared__ memory
  u32 dyn;                   // where its dynamic part starts
  const u8 *args;            // the kernel's arguments, packed as the module's table says
} __attribute__((aligned(64))) nfc_thr;
typedef struct nfc_warp {
  u32 ready, alive, waiting, nz;    // the scheduler's: lanes that can run, that have not ended, that wait at an operation, and
                                    // of those the ones whose first word is not zero
  u32 red_group, red_op, red_val;   // a reduction of the last operation: its lanes, which one, and its value (no lanes: none yet)
  u32 n;
  nfc_thr *lane[32];
  u32 first[32];             // the first word of each lane at the operation that was last resolved,
  u32 snap[32][12];          // and all the words of a lane that gave more than one
} __attribute__((aligned(64))) nfc_warp;

// kernel_rt.c
void nfc_rt_barrier(nfc_thr *T);
void nfc_rt_exchange(nfc_thr *T);
void nfc_rt_trap(nfc_thr *T);
int nfc_rt_printf(nfc_thr *T, const char *format, ...);   // a kernel's printf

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
  const nfc_var *vars;   // the variables of the kernel's module in global memory, for a kernel written by hand (nfc_launch_var)
  u32 nvars;
  u8 *globals;
} nfc_launch;
// A variable of the launch's module by the end of its name (a static variable's name begins with a mark of its file) and its
// size: where it is, or null. A kernel written by hand reads what the compiled kernel reads from it.
NFC_INLINE u8 *nfc_launch_var(const nfc_launch *l, const char *tail, u32 size) {
  const size_t n = __builtin_strlen(tail);
  for (u32 i = 0; i < l->nvars; i++) {
    const size_t m = __builtin_strlen(l->vars[i].name);
    if (l->vars[i].size == size && m >= n && !__builtin_memcmp(l->vars[i].name + m - n, tail, n)) return l->globals + l->vars[i].off;
  }
  return 0;
}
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
  return p ? T->warp->first[j & 31u] : v;
}
NFC_INLINE u32 nfc_ballot_sync(nfc_thr *T, u32 mask, bool p) { T->pub[0] = p; nfc_x(T, mask, 1); return T->x_nz & mask; }
NFC_INLINE u32 nfc_any_sync(nfc_thr *T, u32 mask, bool p) { return nfc_ballot_sync(T, mask, p) != 0; }
NFC_INLINE u32 nfc_all_sync(nfc_thr *T, u32 mask, bool p) { T->pub[0] = !p; nfc_x(T, mask, 1); return (T->x_nz & mask) == 0; }
NFC_INLINE u32 nfc_match_any_sync(nfc_thr *T, u32 mask, u32 v) {
  T->pub[0] = v;
  nfc_x(T, mask, 1);
  u32 r = 0;
  for (u32 l = 0; l < 32; l++) if ((T->x_group >> l & 1) && T->warp->first[l] == v) r |= 1u << l;
  return r & mask;
}
// A reduction is the same value for every lane of its group: the first lane to go on works it out, the others take it.
#define NFC_REDUCE(name, id, TY, get, op) \
  NFC_INLINE TY nfc_reduce_##name(nfc_thr *T, u32 mask, TY v) { \
    T->pub[0] = (u32)v; \
    nfc_x(T, mask, 1); \
    nfc_warp *const W = T->warp; \
    if (W->red_group == T->x_group && W->red_op == id) return (TY)W->red_val; \
    TY r = v; \
    for (u32 g = T->x_group & ~(1u << T->lane); g; g &= g - 1) { const TY o = get(W->first[__builtin_ctz(g)]); r = op; } \
    W->red_group = T->x_group; W->red_op = id; W->red_val = (u32)r; \
    return r; \
  }
NFC_REDUCE(add_u, 1, u32, (u32), r + o) NFC_REDUCE(add_i, 1, i32, (i32), (i32)((u32)r + (u32)o))
NFC_REDUCE(max_u, 2, u32, (u32), o > r ? o : r) NFC_REDUCE(max_i, 3, i32, (i32), o > r ? o : r)
NFC_REDUCE(min_u, 4, u32, (u32), o < r ? o : r) NFC_REDUCE(min_i, 5, i32, (i32), o < r ? o : r)
NFC_REDUCE(and_u, 6, u32, (u32), r & o) NFC_REDUCE(or_u, 7, u32, (u32), r | o) NFC_REDUCE(xor_u, 8, u32, (u32), r ^ o)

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
// 2^a. Below 2^-150 it is zero, which a library gets to slowly (an underflow); a half is zero from 2^-25 down.
NFC_INLINE f32 nfc_exp2f(f32 a) { return a < -150.0f ? 0.0f : __builtin_exp2f(a); }
NFC_INLINE f32 nfc_exp2f_half(f32 a) { return a <= -25.0f ? 0.0f : __builtin_exp2f(a); }
#define NFC_F1(name, expr) NFC_INLINE f32 nfc_##name(nfc_thr *T, f32 a) { (void)T; return expr; }
#define NFC_F2(name, expr) NFC_INLINE f32 nfc_##name(nfc_thr *T, f32 a, f32 b) { (void)T; return expr; }
// floorf and its kin without the library (a call of 56 ns on a Hexagon V68, where a float has no such instruction): below 2^23 a
// float goes to an integer and back, from there on it is an integer already. A zero keeps its sign and a NaN becomes quiet, as the
// library has them (tests/cuda/cpu/rounding.c compares every float).
NFC_INLINE f32 nfc_floor1(f32 a) {
  if (!(__builtin_fabsf(a) < 8388608.0f)) return a + 0.0f;
  const f32 t = (f32)(i32)a, r = t > a ? t - 1.0f : t;
  return r == a ? a : r;
}
NFC_INLINE f32 nfc_trunc1(f32 a) {
  if (!(__builtin_fabsf(a) < 8388608.0f)) return a + 0.0f;
  return nfc_f32_of(nfc_u32_of((f32)(i32)a) | (nfc_u32_of(a) & 0x80000000u));
}
NFC_INLINE f32 nfc_rint1(f32 a) {   // to the nearest, ties to even
  const f32 m = __builtin_fabsf(a);
  if (!(m < 8388608.0f)) return a + 0.0f;
  return nfc_f32_of(nfc_u32_of((m + 8388608.0f) - 8388608.0f) | (nfc_u32_of(a) & 0x80000000u));
}
NFC_F1(fabsf, __builtin_fabsf(a)) NFC_F1(floorf, nfc_floor1(a)) NFC_F1(ceilf, -nfc_floor1(-a)) NFC_F1(truncf, nfc_trunc1(a))
NFC_F1(rintf, nfc_rint1(a)) NFC_F1(sqrtf, __builtin_sqrtf(a)) NFC_F1(fsqrt_rn, __builtin_sqrtf(a)) NFC_F1(rsqrtf, 1.0f / __builtin_sqrtf(a))
NFC_F1(frcp_rn, 1.0f / a) NFC_F1(log2f, __builtin_log2f(a)) NFC_F1(logf, __builtin_logf(a)) NFC_F1(expf, __builtin_expf(a))
NFC_F1(exp2_approx, nfc_exp2f(a)) NFC_F1(sin_approx, __builtin_sinf(a)) NFC_F1(cos_approx, __builtin_cosf(a)) NFC_F1(tanh_approx, __builtin_tanhf(a))
NFC_F1(saturatef, a != a ? 0.0f : a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a)
NFC_F2(fmaxf, __builtin_fmaxf(a, b)) NFC_F2(fminf, __builtin_fminf(a, b)) NFC_F2(fdividef, a / b)
NFC_F2(fadd_rn, a + b) NFC_F2(fsub_rn, a - b) NFC_F2(fmul_rn, a * b) NFC_F2(fdiv_rn, a / b)
NFC_INLINE f32 nfc_fmaf(nfc_thr *T, f32 a, f32 b, f32 c) { (void)T; return __builtin_fmaf(a, b, c); }
NFC_INLINE f32 nfc_ffma_rn(nfc_thr *T, f32 a, f32 b, f32 c) { (void)T; return __builtin_fmaf(a, b, c); }
NFC_INLINE f64 nfc_sqrt(nfc_thr *T, f64 a) { (void)T; return __builtin_sqrt(a); }
// the rest of double precision that a loop of lib/stdpar may call (the C library's, by the device's names)
#define NFC_D1(name, expr) NFC_INLINE f64 nfc_##name(nfc_thr *T, f64 a) { (void)T; return expr; }
#define NFC_D2(name, expr) NFC_INLINE f64 nfc_##name(nfc_thr *T, f64 a, f64 b) { (void)T; return expr; }
NFC_D1(fabs, __builtin_fabs(a)) NFC_D1(floor, __builtin_floor(a)) NFC_D1(ceil, __builtin_ceil(a)) NFC_D1(trunc, __builtin_trunc(a))
NFC_D1(rint, __builtin_rint(a)) NFC_D2(fmin, __builtin_fmin(a, b)) NFC_D2(fmax, __builtin_fmax(a, b))
NFC_INLINE f64 nfc_fma(nfc_thr *T, f64 a, f64 b, f64 c) { (void)T; return __builtin_fma(a, b, c); }
// and the rest of the C library's math, which a processor has (lib/stdpar's loops on it; a GPU's kernels have their own)
NFC_D1(exp, __builtin_exp(a)) NFC_D1(exp2, __builtin_exp2(a)) NFC_D1(expm1, __builtin_expm1(a)) NFC_D1(log, __builtin_log(a))
NFC_D1(log2, __builtin_log2(a)) NFC_D1(log10, __builtin_log10(a)) NFC_D1(log1p, __builtin_log1p(a)) NFC_D1(sin, __builtin_sin(a))
NFC_D1(cos, __builtin_cos(a)) NFC_D1(tan, __builtin_tan(a)) NFC_D1(asin, __builtin_asin(a)) NFC_D1(acos, __builtin_acos(a))
NFC_D1(atan, __builtin_atan(a)) NFC_D1(sinh, __builtin_sinh(a)) NFC_D1(cosh, __builtin_cosh(a)) NFC_D1(tanh, __builtin_tanh(a))
NFC_D1(cbrt, __builtin_cbrt(a)) NFC_D1(erf, __builtin_erf(a)) NFC_D1(erfc, __builtin_erfc(a)) NFC_D1(round, __builtin_round(a))
NFC_D2(pow, __builtin_pow(a, b)) NFC_D2(atan2, __builtin_atan2(a, b)) NFC_D2(hypot, __builtin_hypot(a, b)) NFC_D2(fmod, __builtin_fmod(a, b))
NFC_D2(copysign, __builtin_copysign(a, b))
NFC_F1(sinf, __builtin_sinf(a)) NFC_F1(cosf, __builtin_cosf(a)) NFC_F1(tanf, __builtin_tanf(a)) NFC_F1(asinf, __builtin_asinf(a))
NFC_F1(acosf, __builtin_acosf(a)) NFC_F1(atanf, __builtin_atanf(a)) NFC_F1(sinhf, __builtin_sinhf(a)) NFC_F1(coshf, __builtin_coshf(a))
NFC_F1(tanhf, __builtin_tanhf(a)) NFC_F1(c_exp2f, __builtin_exp2f(a)) NFC_F1(expm1f, __builtin_expm1f(a)) NFC_F1(log10f, __builtin_log10f(a))
NFC_F1(log1pf, __builtin_log1pf(a)) NFC_F1(cbrtf, __builtin_cbrtf(a)) NFC_F1(erff, __builtin_erff(a)) NFC_F1(erfcf, __builtin_erfcf(a))
NFC_F1(roundf, __builtin_roundf(a))
NFC_F2(powf, __builtin_powf(a, b)) NFC_F2(atan2f, __builtin_atan2f(a, b)) NFC_F2(hypotf, __builtin_hypotf(a, b)) NFC_F2(fmodf, __builtin_fmodf(a, b))
NFC_F2(copysignf, __builtin_copysignf(a, b))
// and what a kernel may call of it besides (cuda-rewrite's builtins under __NFCXX_CPU__)
NFC_D1(asinh, __builtin_asinh(a)) NFC_D1(acosh, __builtin_acosh(a)) NFC_D1(atanh, __builtin_atanh(a)) NFC_D1(lgamma, __builtin_lgamma(a))
NFC_D1(tgamma, __builtin_tgamma(a)) NFC_D1(logb, __builtin_logb(a)) NFC_D1(nearbyint, __builtin_nearbyint(a))
NFC_D2(fdim, __builtin_fdim(a, b)) NFC_D2(remainder, __builtin_remainder(a, b)) NFC_D2(nextafter, __builtin_nextafter(a, b))
NFC_F1(asinhf, __builtin_asinhf(a)) NFC_F1(acoshf, __builtin_acoshf(a)) NFC_F1(atanhf, __builtin_atanhf(a)) NFC_F1(lgammaf, __builtin_lgammaf(a))
NFC_F1(tgammaf, __builtin_tgammaf(a)) NFC_F1(logbf, __builtin_logbf(a))
NFC_F2(fdimf, __builtin_fdimf(a, b)) NFC_F2(remainderf, __builtin_remainderf(a, b)) NFC_F2(nextafterf, __builtin_nextafterf(a, b))
NFC_F1(c_expf, __builtin_expf(a)) NFC_F1(c_logf, __builtin_logf(a)) NFC_F1(c_log2f, __builtin_log2f(a)) NFC_F1(c_fabsf, __builtin_fabsf(a))
NFC_F1(c_floorf, __builtin_floorf(a)) NFC_F1(c_ceilf, __builtin_ceilf(a)) NFC_F1(c_rintf, __builtin_rintf(a))
NFC_F2(c_fminf, __builtin_fminf(a, b)) NFC_F2(c_fmaxf, __builtin_fmaxf(a, b))
// (the Bessel functions are no builtins of every compiler: the C library's, by their symbols)
extern double nfc_libm_j0(double) __asm__("j0");
extern double nfc_libm_j1(double) __asm__("j1");
extern double nfc_libm_y0(double) __asm__("y0");
extern double nfc_libm_y1(double) __asm__("y1");
extern double nfc_libm_jn(int, double) __asm__("jn");
extern double nfc_libm_yn(int, double) __asm__("yn");
NFC_D1(j0, nfc_libm_j0(a)) NFC_D1(j1, nfc_libm_j1(a)) NFC_D1(y0, nfc_libm_y0(a)) NFC_D1(y1, nfc_libm_y1(a))
NFC_INLINE f64 nfc_jn(nfc_thr *T, i32 n, f64 a) { (void)T; return nfc_libm_jn(n, a); }
NFC_INLINE f64 nfc_yn(nfc_thr *T, i32 n, f64 a) { (void)T; return nfc_libm_yn(n, a); }
NFC_INLINE i32 nfc_ilogb(nfc_thr *T, f64 a) { (void)T; return __builtin_ilogb(a); }
NFC_INLINE i32 nfc_ilogbf(nfc_thr *T, f32 a) { (void)T; return __builtin_ilogbf(a); }
NFC_INLINE f64 nfc_scalbn(nfc_thr *T, f64 a, i32 n) { (void)T; return __builtin_scalbn(a, n); }
NFC_INLINE f32 nfc_scalbnf(nfc_thr *T, f32 a, i32 n) { (void)T; return __builtin_scalbnf(a, n); }
// the C library's heap: a kernel's malloc and free, new and delete (on a DSP the DSP's)
NFC_INLINE void *nfc_malloc(nfc_thr *T, u64 n) { (void)T; return __builtin_malloc((__SIZE_TYPE__)n); }
NFC_INLINE void nfc_free(nfc_thr *T, void *p) { (void)T; __builtin_free(p); }

// ---- __int128 and long double in a kernel (the front end's calls, be/nfcxx_ldrt.c on the host): a 128-bit integer is 16 bytes
// in memory, and every operation is a call with pointers to its operands, the result written through the first. Two words
// here, since a DSP's compiler has no 128-bit type. A zero divisor, a shift count outside 0 .. 127 and a conversion of a value
// that does not fit trap.
typedef struct { u64 lo, hi; } nfc_w128;
NFC_INLINE nfc_w128 nfc_w128_rd(const void *p) { nfc_w128 v; __builtin_memcpy(&v, p, 16); return v; }
NFC_INLINE void nfc_w128_wr(void *p, nfc_w128 v) { __builtin_memcpy(p, &v, 16); }
NFC_INLINE u64 nfc_mulhi64(u64 x, u64 y) {
  const u64 a = x >> 32, b = x & 0xffffffffu, c = y >> 32, d = y & 0xffffffffu;
  const u64 bd = b * d, ad = a * d, bc = b * c, mid = (bd >> 32) + (ad & 0xffffffffu) + (bc & 0xffffffffu);
  return a * c + (ad >> 32) + (bc >> 32) + (mid >> 32);
}
NFC_INLINE nfc_w128 nfc_w128_add(nfc_w128 a, nfc_w128 b) { nfc_w128 r; r.lo = a.lo + b.lo; r.hi = a.hi + b.hi + (r.lo < a.lo); return r; }
NFC_INLINE nfc_w128 nfc_w128_sub(nfc_w128 a, nfc_w128 b) { nfc_w128 r; r.lo = a.lo - b.lo; r.hi = a.hi - b.hi - (a.lo < b.lo); return r; }
NFC_INLINE nfc_w128 nfc_w128_neg(nfc_w128 a) { nfc_w128 z = {0, 0}; return nfc_w128_sub(z, a); }
NFC_INLINE nfc_w128 nfc_w128_shl(nfc_w128 a, unsigned n) {
  nfc_w128 r;
  if (n == 0) return a;
  if (n >= 64) { r.hi = a.lo << (n - 64); r.lo = 0; } else { r.hi = (a.hi << n) | (a.lo >> (64 - n)); r.lo = a.lo << n; }
  return r;
}
NFC_INLINE nfc_w128 nfc_w128_shr(nfc_w128 a, unsigned n) {
  nfc_w128 r;
  if (n == 0) return a;
  if (n >= 64) { r.lo = a.hi >> (n - 64); r.hi = 0; } else { r.lo = (a.lo >> n) | (a.hi << (64 - n)); r.hi = a.hi >> n; }
  return r;
}
NFC_INLINE int nfc_w128_ltu(nfc_w128 a, nfc_w128 b) { return a.hi < b.hi || (a.hi == b.hi && a.lo < b.lo); }
NFC_INLINE int nfc_w128_lts(nfc_w128 a, nfc_w128 b) { return (i64)a.hi < (i64)b.hi || (a.hi == b.hi && a.lo < b.lo); }
// the quotient, and the remainder through rem: a bit of the quotient a step
NFC_INLINE nfc_w128 nfc_w128_divu(nfc_w128 a, nfc_w128 b, nfc_w128 *rem) {
  nfc_w128 q = {0, 0}, r = {0, 0};
  if (!(b.lo | b.hi)) __builtin_trap();
  for (int k = 127; k >= 0; k--) {
    r = nfc_w128_shl(r, 1);
    r.lo |= (k >= 64 ? a.hi >> (k - 64) : a.lo >> k) & 1u;
    if (!nfc_w128_ltu(r, b)) { r = nfc_w128_sub(r, b); if (k >= 64) q.hi |= (u64)1 << (k - 64); else q.lo |= (u64)1 << k; }
  }
  *rem = r;
  return q;
}
#define NFC_I128_BIN(name, ...) NFC_INLINE void nfc_##name(nfc_thr *T, void *d, const void *pa, const void *pb) { \
    (void)T; const nfc_w128 a = nfc_w128_rd(pa), b = nfc_w128_rd(pb); nfc_w128 r; (void)a; (void)b; __VA_ARGS__; nfc_w128_wr(d, r); }
NFC_I128_BIN(i128_add, r = nfc_w128_add(a, b)) NFC_I128_BIN(i128_sub, r = nfc_w128_sub(a, b))
NFC_I128_BIN(i128_mul, (r.lo = a.lo * b.lo, r.hi = nfc_mulhi64(a.lo, b.lo) + a.lo * b.hi + a.hi * b.lo))
NFC_I128_BIN(i128_and, (r.lo = a.lo & b.lo, r.hi = a.hi & b.hi)) NFC_I128_BIN(i128_or, (r.lo = a.lo | b.lo, r.hi = a.hi | b.hi))
NFC_I128_BIN(i128_xor, (r.lo = a.lo ^ b.lo, r.hi = a.hi ^ b.hi))
NFC_I128_BIN(i128_div_u, { nfc_w128 m; r = nfc_w128_divu(a, b, &m); }) NFC_I128_BIN(i128_rem_u, { nfc_w128 m; (void)nfc_w128_divu(a, b, &m); r = m; })
NFC_I128_BIN(i128_div_s, { nfc_w128 m; const int na = (i64)a.hi < 0, nb = (i64)b.hi < 0;
                      r = nfc_w128_divu(na ? nfc_w128_neg(a) : a, nb ? nfc_w128_neg(b) : b, &m); if (na != nb) r = nfc_w128_neg(r); })
NFC_I128_BIN(i128_rem_s, { nfc_w128 m; const int na = (i64)a.hi < 0, nb = (i64)b.hi < 0;
                      (void)nfc_w128_divu(na ? nfc_w128_neg(a) : a, nb ? nfc_w128_neg(b) : b, &m); r = na ? nfc_w128_neg(m) : m; })
NFC_INLINE void nfc_i128_neg(nfc_thr *T, void *d, const void *a) { (void)T; nfc_w128_wr(d, nfc_w128_neg(nfc_w128_rd(a))); }
NFC_INLINE void nfc_i128_not(nfc_thr *T, void *d, const void *a) { (void)T; nfc_w128 v = nfc_w128_rd(a); v.lo = ~v.lo; v.hi = ~v.hi; nfc_w128_wr(d, v); }
NFC_INLINE void nfc_i128_copy(nfc_thr *T, void *d, const void *a) { (void)T; nfc_w128_wr(d, nfc_w128_rd(a)); }
NFC_INLINE void nfc_i128_shl(nfc_thr *T, void *d, const void *a, i64 n) { (void)T; if (n < 0 || n > 127) __builtin_trap(); nfc_w128_wr(d, nfc_w128_shl(nfc_w128_rd(a), (unsigned)n)); }
NFC_INLINE void nfc_i128_shr_u(nfc_thr *T, void *d, const void *a, i64 n) { (void)T; if (n < 0 || n > 127) __builtin_trap(); nfc_w128_wr(d, nfc_w128_shr(nfc_w128_rd(a), (unsigned)n)); }
NFC_INLINE void nfc_i128_shr_s(nfc_thr *T, void *d, const void *a, i64 n) {
  (void)T;
  if (n < 0 || n > 127) __builtin_trap();
  const nfc_w128 v = nfc_w128_rd(a);
  nfc_w128 r = nfc_w128_shr(v, (unsigned)n);
  if ((i64)v.hi < 0 && n) { const nfc_w128 ones = {~(u64)0, ~(u64)0}; const nfc_w128 fill = nfc_w128_shl(ones, 128 - (unsigned)n); r.lo |= fill.lo; r.hi |= fill.hi; }
  nfc_w128_wr(d, r);
}
NFC_INLINE i32 nfc_i128_clz(nfc_thr *T, const void *a) { (void)T; const nfc_w128 v = nfc_w128_rd(a); return v.hi ? __builtin_clzll(v.hi) : v.lo ? 64 + __builtin_clzll(v.lo) : 128; }
NFC_INLINE i32 nfc_i128_ctz(nfc_thr *T, const void *a) { (void)T; const nfc_w128 v = nfc_w128_rd(a); return v.lo ? __builtin_ctzll(v.lo) : v.hi ? 64 + __builtin_ctzll(v.hi) : 128; }
NFC_INLINE i32 nfc_i128_popcount(nfc_thr *T, const void *a) { (void)T; const nfc_w128 v = nfc_w128_rd(a); return __builtin_popcountll(v.lo) + __builtin_popcountll(v.hi); }
NFC_INLINE i64 nfc_i128_count(nfc_thr *T, const void *a) { (void)T; const nfc_w128 v = nfc_w128_rd(a); return v.hi || (i64)v.lo < 0 ? -1 : (i64)v.lo; }
NFC_INLINE i32 nfc_i128_eq(nfc_thr *T, const void *a, const void *b) { (void)T; const nfc_w128 x = nfc_w128_rd(a), y = nfc_w128_rd(b); return x.lo == y.lo && x.hi == y.hi; }
NFC_INLINE i32 nfc_i128_ne(nfc_thr *T, const void *a, const void *b) { (void)T; const nfc_w128 x = nfc_w128_rd(a), y = nfc_w128_rd(b); return x.lo != y.lo || x.hi != y.hi; }
NFC_INLINE i32 nfc_i128_lt_u(nfc_thr *T, const void *a, const void *b) { (void)T; return nfc_w128_ltu(nfc_w128_rd(a), nfc_w128_rd(b)); }
NFC_INLINE i32 nfc_i128_le_u(nfc_thr *T, const void *a, const void *b) { (void)T; return !nfc_w128_ltu(nfc_w128_rd(b), nfc_w128_rd(a)); }
NFC_INLINE i32 nfc_i128_lt_s(nfc_thr *T, const void *a, const void *b) { (void)T; return nfc_w128_lts(nfc_w128_rd(a), nfc_w128_rd(b)); }
NFC_INLINE i32 nfc_i128_le_s(nfc_thr *T, const void *a, const void *b) { (void)T; return !nfc_w128_lts(nfc_w128_rd(b), nfc_w128_rd(a)); }
NFC_INLINE i32 nfc_i128_nz(nfc_thr *T, const void *a) { (void)T; const nfc_w128 v = nfc_w128_rd(a); return (v.lo | v.hi) != 0; }
NFC_INLINE void nfc_i128_from_s64(nfc_thr *T, void *d, i64 v) { (void)T; nfc_w128 r; r.lo = (u64)v; r.hi = v < 0 ? ~(u64)0 : 0; nfc_w128_wr(d, r); }
NFC_INLINE void nfc_i128_from_u64(nfc_thr *T, void *d, u64 v) { (void)T; nfc_w128 r; r.lo = v; r.hi = 0; nfc_w128_wr(d, r); }
NFC_INLINE u64 nfc_i128_lo64(nfc_thr *T, const void *a) { (void)T; return nfc_w128_rd(a).lo; }
// to a floating type: the top 64 bits with the rest as a sticky bit, so that the conversion rounds once
NFC_INLINE u64 nfc_w128_top(nfc_w128 v, int *shift) {
  if (!v.hi) { *shift = 0; return v.lo; }
  const int s = 64 - __builtin_clzll(v.hi);
  const nfc_w128 t = nfc_w128_shr(v, (unsigned)s), back = nfc_w128_shl(t, (unsigned)s);
  *shift = s;
  return t.lo | (back.lo != v.lo || back.hi != v.hi);
}
NFC_INLINE f64 nfc_i128_to_f64_u(nfc_thr *T, const void *a) { (void)T; int s; const u64 m = nfc_w128_top(nfc_w128_rd(a), &s); return __builtin_scalbn((f64)m, s); }
NFC_INLINE f32 nfc_i128_to_f32_u(nfc_thr *T, const void *a) { (void)T; int s; const u64 m = nfc_w128_top(nfc_w128_rd(a), &s); return __builtin_scalbnf((f32)m, s); }
NFC_INLINE f64 nfc_i128_to_f64_s(nfc_thr *T, const void *a) {
  (void)T; int s; const nfc_w128 v = nfc_w128_rd(a); const int neg = (i64)v.hi < 0; const u64 m = nfc_w128_top(neg ? nfc_w128_neg(v) : v, &s);
  const f64 r = __builtin_scalbn((f64)m, s); return neg ? -r : r;
}
NFC_INLINE f32 nfc_i128_to_f32_s(nfc_thr *T, const void *a) {
  (void)T; int s; const nfc_w128 v = nfc_w128_rd(a); const int neg = (i64)v.hi < 0; const u64 m = nfc_w128_top(neg ? nfc_w128_neg(v) : v, &s);
  const f32 r = __builtin_scalbnf((f32)m, s); return neg ? -r : r;
}
// from a double (toward zero): its 53 bits moved to their place
NFC_INLINE void nfc_w128_from_f64(void *d, f64 x, int sgn) {
  int e;
  if (x != x) __builtin_trap();
  const int neg = x < 0;
  const f64 t = __builtin_trunc(neg ? -x : x);
  if ((neg && !sgn && t != 0) || t >= (sgn ? 0x1p127 : 0x1p128)) { if (!(neg && sgn && t == 0x1p127)) __builtin_trap(); }
  nfc_w128 r = {0, 0};
  if (t != 0) {
    const f64 fr = __builtin_frexp(t, &e);   // t = fr 2^e, fr in [0.5, 1)
    r.lo = (u64)__builtin_scalbn(fr, 53);
    r = e >= 53 ? nfc_w128_shl(r, (unsigned)(e - 53)) : nfc_w128_shr(r, (unsigned)(53 - e));
  }
  nfc_w128_wr(d, neg ? nfc_w128_neg(r) : r);
}
NFC_INLINE void nfc_i128_from_f64_s(nfc_thr *T, void *d, f64 x) { (void)T; nfc_w128_from_f64(d, x, 1); }
NFC_INLINE void nfc_i128_from_f64_u(nfc_thr *T, void *d, f64 x) { (void)T; nfc_w128_from_f64(d, x, 0); }
NFC_INLINE void nfc_i128_from_f32_s(nfc_thr *T, void *d, f32 x) { (void)T; nfc_w128_from_f64(d, (f64)x, 1); }
NFC_INLINE void nfc_i128_from_f32_u(nfc_thr *T, void *d, f32 x) { (void)T; nfc_w128_from_f64(d, (f64)x, 0); }

// long double: the front end's is x87's 80 bits in 16 bytes, and its constants are those bits. A processor that has the
// type computes in it; another one (a DSP) computes in double and keeps the format in memory.
#if defined(__x86_64__) || defined(__i386__)
typedef long double nfc_ld;
NFC_INLINE nfc_ld nfc_ld_rd(const void *p) { nfc_ld v = 0; __builtin_memcpy(&v, p, 10); return v; }
NFC_INLINE void nfc_ld_wr(void *p, nfc_ld v) { __builtin_memset(p, 0, 16); __builtin_memcpy(p, &v, 10); }
#else
typedef f64 nfc_ld;
NFC_INLINE nfc_ld nfc_ld_rd(const void *p) {
  u64 m; u16 se;
  __builtin_memcpy(&m, p, 8); __builtin_memcpy(&se, (const u8 *)p + 8, 2);
  const int e = se & 0x7fff;
  f64 v;
  if (e == 0x7fff) v = (m << 1) ? __builtin_nan("") : __builtin_inf();
  else if (!m) v = 0.0;
  else v = __builtin_scalbn((f64)m, (e ? e : 1) - 16383 - 63);
  return (se & 0x8000) ? -v : v;
}
NFC_INLINE void nfc_ld_wr(void *p, nfc_ld v) {
  u64 m = 0; u16 se = __builtin_signbit(v) ? 0x8000 : 0;
  if (v != v) { m = 0xc000000000000000ull; se |= 0x7fff; }
  else if (v - v != 0) { m = 0x8000000000000000ull; se |= 0x7fff; }
  else if (v != 0) { int e; const f64 fr = __builtin_frexp(__builtin_fabs(v), &e); m = (u64)__builtin_scalbn(fr, 53) << 11; se |= (u16)(e - 1 + 16383); }
  __builtin_memset(p, 0, 16); __builtin_memcpy(p, &m, 8); __builtin_memcpy((u8 *)p + 8, &se, 2);
}
#endif
#define NFC_LD_BIN(name, op) NFC_INLINE void nfc_##name(nfc_thr *T, void *d, const void *a, const void *b) { (void)T; nfc_ld_wr(d, nfc_ld_rd(a) op nfc_ld_rd(b)); }
#define NFC_LD_CMP(name, op) NFC_INLINE i32 nfc_##name(nfc_thr *T, const void *a, const void *b) { (void)T; return nfc_ld_rd(a) op nfc_ld_rd(b); }
NFC_LD_BIN(ld_add, +) NFC_LD_BIN(ld_sub, -) NFC_LD_BIN(ld_mul, *) NFC_LD_BIN(ld_div, /)
NFC_LD_CMP(ld_eq, ==) NFC_LD_CMP(ld_ne, !=) NFC_LD_CMP(ld_lt, <) NFC_LD_CMP(ld_le, <=) NFC_LD_CMP(ld_gt, >) NFC_LD_CMP(ld_ge, >=)
NFC_INLINE void nfc_ld_neg(nfc_thr *T, void *d, const void *a) { (void)T; nfc_ld_wr(d, -nfc_ld_rd(a)); }
NFC_INLINE i32 nfc_ld_nz(nfc_thr *T, const void *a) { (void)T; return nfc_ld_rd(a) != 0; }
NFC_INLINE i32 nfc_ld_isunordered(nfc_thr *T, const void *a, const void *b) { (void)T; const nfc_ld x = nfc_ld_rd(a), y = nfc_ld_rd(b); return x != x || y != y; }
NFC_INLINE void nfc_ld_from_s64(nfc_thr *T, void *d, i64 v) { (void)T; nfc_ld_wr(d, (nfc_ld)v); }
NFC_INLINE void nfc_ld_from_u64(nfc_thr *T, void *d, u64 v) { (void)T; nfc_ld_wr(d, (nfc_ld)v); }
NFC_INLINE void nfc_ld_from_f32(nfc_thr *T, void *d, f32 v) { (void)T; nfc_ld_wr(d, (nfc_ld)v); }
NFC_INLINE void nfc_ld_from_f64(nfc_thr *T, void *d, f64 v) { (void)T; nfc_ld_wr(d, (nfc_ld)v); }
NFC_INLINE f32 nfc_ld_to_f32(nfc_thr *T, const void *a) { (void)T; return (f32)nfc_ld_rd(a); }
NFC_INLINE f64 nfc_ld_to_f64(nfc_thr *T, const void *a) { (void)T; return (f64)nfc_ld_rd(a); }
// between the two: the words as two products by powers of two, and back by a quotient
NFC_INLINE void nfc_i128_to_ld_u(nfc_thr *T, void *d, const void *a) { (void)T; const nfc_w128 v = nfc_w128_rd(a); nfc_ld_wr(d, (nfc_ld)v.hi * (nfc_ld)0x1p64 + (nfc_ld)v.lo); }
NFC_INLINE void nfc_i128_to_ld_s(nfc_thr *T, void *d, const void *a) {
  (void)T; nfc_w128 v = nfc_w128_rd(a); const int neg = (i64)v.hi < 0;
  if (neg) v = nfc_w128_neg(v);
  const nfc_ld r = (nfc_ld)v.hi * (nfc_ld)0x1p64 + (nfc_ld)v.lo;
  nfc_ld_wr(d, neg ? -r : r);
}
NFC_INLINE void nfc_w128_from_ld(void *d, nfc_ld x, int sgn) {
  if (x != x) __builtin_trap();
  const int neg = x < 0;
  nfc_ld t = neg ? -x : x;
  if ((neg && !sgn && t >= 1) || t >= (nfc_ld)(sgn ? 0x1p127 : 0x1p128)) { if (!(neg && sgn && t == (nfc_ld)0x1p127)) __builtin_trap(); }
  nfc_w128 r;
  r.hi = (u64)(t * (nfc_ld)0x1p-64);
  r.lo = (u64)(t - (nfc_ld)r.hi * (nfc_ld)0x1p64);
  nfc_w128_wr(d, neg ? nfc_w128_neg(r) : r);
}
NFC_INLINE void nfc_i128_from_ld_s(nfc_thr *T, void *d, const void *a) { (void)T; nfc_w128_from_ld(d, nfc_ld_rd(a), 1); }
NFC_INLINE void nfc_i128_from_ld_u(nfc_thr *T, void *d, const void *a) { (void)T; nfc_w128_from_ld(d, nfc_ld_rd(a), 0); }
// (to an integer of `bits` bits, toward zero: a NaN or a value that does not fit traps)
NFC_INLINE i64 nfc_ld_to_s(nfc_thr *T, const void *a, i32 bits) {
  (void)T; const nfc_ld v = nfc_ld_rd(a), lim = (nfc_ld)__builtin_scalbn(1.0, bits - 1);
  if (!(v > -lim - 1 && v < lim)) __builtin_trap();
  return (i64)v;
}
NFC_INLINE u64 nfc_ld_to_u(nfc_thr *T, const void *a, i32 bits) {
  (void)T; const nfc_ld v = nfc_ld_rd(a), lim = (nfc_ld)__builtin_scalbn(1.0, bits);
  if (!(v > -1 && v < lim)) __builtin_trap();
  return (u64)v;
}
NFC_INLINE u32 nfc_rmi_u32(nfc_thr *T, f32 a) { (void)T; return nfc_f2u32((f64)nfc_floor1(a)); }
NFC_INLINE i32 nfc_rni_s32(nfc_thr *T, f32 a) { (void)T; return nfc_f2i32((f64)nfc_rint1(a)); }
// Directed rounding: the nearest float f of the exact value d + e (d the nearest double), moved down where it is above.
NFC_INLINE f32 nfc_next_down(f32 x) { const i32 i = (i32)nfc_u32_of(x); return x == 0.0f ? nfc_f32_of(0x80000001u) : nfc_f32_of((u32)(i > 0 ? i - 1 : i + 1)); }
NFC_INLINE f32 nfc_round_down(f64 d, f64 e) {
  const f32 f = (f32)d;
  if (f != f || __builtin_isinf(f)) return __builtin_isinf(d) || f != f || f < 0.0f ? f : nfc_next_down(f);
  return (f64)f > d || ((f64)f == d && e < 0.0) ? nfc_next_down(f) : f;
}
// a * b + c rounded down. A Hexagon DSP has the rounding of its float instructions in its status register (USR, bits 22 and 23:
// 2 is down), so there the fused instruction gives it; measured on a V68, 28 ns with doubles. Elsewhere doubles do: the product is
// exact in one, and what the sum with c lacks tells on which side the nearest float is.
#ifdef __hexagon__
NFC_INLINE f32 nfc_ffma_rm(nfc_thr *T, f32 a, f32 b, f32 c) {
  (void)T;
  u32 keep, down;
  __asm__("%1 = usr\n%2 = setbit(%1, #23)\n%2 = clrbit(%2, #22)\nusr = %2\n%0 += sfmpy(%3, %4)\nusr = %1"
          : "+r"(c), "=&r"(keep), "=&r"(down) : "r"(a), "r"(b));
  return c;
}
#define NFC_FFMA_RM nfc_ffma_rm_wide
#else
#define NFC_FFMA_RM nfc_ffma_rm
#endif
NFC_INLINE f32 NFC_FFMA_RM(nfc_thr *T, f32 a, f32 b, f32 c) {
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
// NFC_NATIVE_HALF: the processor converts (x86 with F16C, AArch64). It makes a signaling NaN quiet, which the code below keeps.
#ifndef NFC_NATIVE_HALF
#if defined(__F16C__) || defined(__aarch64__)
#define NFC_NATIVE_HALF 1
#else
#define NFC_NATIVE_HALF 0
#endif
#endif
#if NFC_NATIVE_HALF && defined(__F16C__)
#include <immintrin.h>
NFC_INLINE f32 nfc_h2f(nfc_thr *T, u16 h) { (void)T; return _cvtsh_ss(h); }
NFC_INLINE u16 nfc_f2h_rn(nfc_thr *T, f32 x) { (void)T; return _cvtss_sh(x, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC); }
#elif NFC_NATIVE_HALF
NFC_INLINE f32 nfc_h2f(nfc_thr *T, u16 h) { (void)T; __fp16 v; __builtin_memcpy(&v, &h, 2); return (f32)v; }
NFC_INLINE u16 nfc_f2h_rn(nfc_thr *T, f32 x) { (void)T; const __fp16 v = (__fp16)x; u16 h; __builtin_memcpy(&h, &v, 2); return h; }
#else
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
#endif
// A half that keeps its float beside its bits (the emitter's, tools/pathb-c-emit): nfc_hr is the float of the nearest half, which
// is nfc_h2f(nfc_f2h_rn(x)), and nfc_hpk is the bits of it, which is nfc_f2h_rn. Below 65520 both are a few operations: from
// 2^-14 on the float's bits (a half has 11 of its 24), below it on the float (a half there is a multiple of 2^-24, which the
// sum with 0.5 rounds to). The rest (overflow, infinities, NaN) goes the long way.
NFC_INLINE f32 nfc_hr(f32 x) {
#if NFC_NATIVE_HALF
  return nfc_h2f(0, nfc_f2h_rn(0, x));
#else
  const u32 b = nfc_u32_of(x), a = b & 0x7fffffffu;
  if (a - 0x38800000u < 0x477ff000u - 0x38800000u) return nfc_f32_of((b + 0xfffu + (b >> 13 & 1u)) & ~0x1fffu);
  if (a < 0x38800000u) return nfc_f32_of(nfc_u32_of((nfc_f32_of(a) + 0.5f) - 0.5f) | (b & 0x80000000u));
  return nfc_h2f(0, nfc_f2h_rn(0, x));
#endif
}
NFC_INLINE u16 nfc_hpk(f32 x) {
#if NFC_NATIVE_HALF
  return nfc_f2h_rn(0, x);
#else
  const u32 b = nfc_u32_of(x), a = b & 0x7fffffffu;
  if (a - 0x38800000u < 0x47800000u - 0x38800000u && !(b & 0x1fffu)) return (u16)((b >> 16 & 0x8000u) | ((a - 0x38000000u) >> 13));
  if (a < 0x38800000u) {
    const f32 v = nfc_f32_of(a) * 16777216.0f;
    const u32 i = (u32)v;
    if ((f32)i == v) return (u16)((b >> 16 & 0x8000u) | i);
  }
  return nfc_f2h_rn(0, x);
#endif
}
// cuda_fp8.h's e4m3 (a sign, 4 bits of exponent with the bias 7, 3 of mantissa; 0x7f is a NaN) as a half: the device prelude's
// __nv_cvt_fp8x2_to_halfraw2 on a processor. The value is exact in a half; below 2^-6 it is a multiple of 2^-9. A NaN has no sign.
NFC_INLINE u32 nfc_e4m3_h(u32 x) {
  const u32 a = x & 0x7fu, s = (x & 0x80u) << 8;
  if (a == 0x7fu) return 0x7fffu;
  if (a >= 8u) return s | (((a >> 3) + 8u) << 10) | ((a & 7u) << 7);
  if (!a) return s;
  const u32 k = 31u - (u32)__builtin_clz(a);
  return s | ((k + 6u) << 10) | ((a - (1u << k)) << (10u - k));
}
NFC_INLINE u32 nfc_e4m3x2_h2(nfc_thr *T, u32 x) { (void)T; return nfc_e4m3_h(x) | nfc_e4m3_h(x >> 8) << 16; }
NFC_INLINE u32 nfc_hpk2(f32 l, f32 h) { return (u32)nfc_hpk(l) | (u32)nfc_hpk(h) << 16; }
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
// the same on the floats of the halves; nfc_hmax_a and nfc_hmin_a: the first operand is the result
NFC_INLINE f32 nfc_hadd_f(f32 a, f32 b) { return nfc_hr(a + b); }
NFC_INLINE f32 nfc_hsub_f(f32 a, f32 b) { return nfc_hr(a - b); }
NFC_INLINE f32 nfc_hmul_f(f32 a, f32 b) { return nfc_hr(a * b); }
NFC_INLINE f32 nfc_hfma_f(f32 a, f32 b, f32 c) { return nfc_hr(__builtin_fmaf(a, b, c)); }
NFC_INLINE bool nfc_hmax_a(f32 a, f32 b) { return a >= b || b != b; }
NFC_INLINE bool nfc_hmin_a(f32 a, f32 b) { return a <= b || b != b; }
NFC_INLINE f32 nfc_hneg_f(f32 a) { return nfc_f32_of(nfc_u32_of(a) ^ 0x80000000u); }
NFC_INLINE f32 nfc_habs_f(f32 a) { return nfc_f32_of(nfc_u32_of(a) & 0x7fffffffu); }
NFC_INLINE f32 nfc_hex2_f(f32 a) { return nfc_hr(nfc_exp2f_half(a)); }
// a half of bits h and float a under mask m: the float of h & m
NFC_INLINE f32 nfc_hand_f(f32 a, u16 h, u16 m) { return m == 0xffffu ? a : !(h & m) ? 0.0f : nfc_h2f(0, (u16)(h & m)); }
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
NFC_INLINE u32 nfc_ex2_h2(u32 a) { return (u32)nfc_f2h_rn(0, nfc_exp2f_half(NFC_HF(a))) | (u32)nfc_f2h_rn(0, nfc_exp2f_half(NFC_HF(a >> 16))) << 16; }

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
// The halves go to the other lanes as their floats (words 0 to 7: A's, 8 to 11: B's), so each is converted once.
NFC_INLINE f32 nfc_dot2(f32 al, f32 ah, f32 bl, f32 bh, f32 c) { return al * bl + ah * bh + c; }
NFC_INLINE void nfc_mma_sum(nfc_thr *T, f32 *d, int a0, int b0) {
  const u32 l = T->lane & ~3u, t = 8u * (T->lane & 3u);
  for (u32 s = 0; s < 4; s++) {
    const f32 *x = (const f32 *)NFC_SNAP(T, l + s) + a0, *p = (const f32 *)NFC_SNAP(T, t + s) + b0, *q = (const f32 *)NFC_SNAP(T, t + 4 + s) + b0;
    d[0] = nfc_dot2(x[0], x[1], p[0], p[1], d[0]); d[1] = nfc_dot2(x[0], x[1], q[0], q[1], d[1]);
    d[2] = nfc_dot2(x[2], x[3], p[0], p[1], d[2]); d[3] = nfc_dot2(x[2], x[3], q[0], q[1], d[3]);
  }
}
NFC_INLINE void nfc_mma8f(nfc_thr *T, f32 *d, f32 a0l, f32 a0h, f32 a1l, f32 a1h, f32 bl, f32 bh, f32 c) {
  f32 *w = (f32 *)T->pub;
  w[0] = a0l; w[1] = a0h; w[2] = a1l; w[3] = a1h; w[8] = bl; w[9] = bh;
  nfc_x(T, 0xffffffffu, 10);
  f32 r[4] = {0, 0, 0, 0};
  nfc_mma_sum(T, r, 0, 8);
  for (int i = 0; i < 4; i++) d[i] = r[i] + c;
}
NFC_INLINE void nfc_mma16f(nfc_thr *T, f32 *d, f32 a0l, f32 a0h, f32 a1l, f32 a1h, f32 a2l, f32 a2h, f32 a3l, f32 a3h, f32 b0l, f32 b0h, f32 b1l, f32 b1h, f32 c) {
  f32 *w = (f32 *)T->pub;
  w[0] = a0l; w[1] = a0h; w[2] = a1l; w[3] = a1h; w[4] = a2l; w[5] = a2h; w[6] = a3l; w[7] = a3h; w[8] = b0l; w[9] = b0h; w[10] = b1l; w[11] = b1h;
  nfc_x(T, 0xffffffffu, 12);
  f32 r[4] = {0, 0, 0, 0}, q[4] = {0, 0, 0, 0};
  nfc_mma_sum(T, r, 0, 8);
  nfc_mma_sum(T, q, 4, 10);
  for (int i = 0; i < 4; i++) d[i] = r[i] + q[i] + c;
}
#define NFC_HL(a) nfc_h2f(0, (u16)(a)), nfc_h2f(0, (u16)((a) >> 16))
NFC_INLINE void nfc_mma8(nfc_thr *T, f32 *d, u32 a0, u32 a1, u32 b, f32 c) { nfc_mma8f(T, d, NFC_HL(a0), NFC_HL(a1), NFC_HL(b), c); }
NFC_INLINE void nfc_mma16(nfc_thr *T, f32 *d, u32 a0, u32 a1, u32 a2, u32 a3, u32 b0, u32 b1, f32 c) {
  nfc_mma16f(T, d, NFC_HL(a0), NFC_HL(a1), NFC_HL(a2), NFC_HL(a3), NFC_HL(b0), NFC_HL(b1), c);
}
#endif
