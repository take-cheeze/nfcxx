/* The __atomic_* and __sync_* calls of --target=rv32, rv32i (docs/notes/pathb-cg.md, "riscv32"): bare-metal RISC-V has no
   libatomic. An operation is made atomic by __nfcxx_atomic_lock and __nfcxx_atomic_unlock, between full fences. Without the A
   extension one hart is assumed and the lock turns the machine's interrupts off (mstatus.MIE, machine mode). With it
   (-march=...a...) the lock is also a word that the harts take in turn. Both are weak: a program that runs elsewhere (user mode,
   a kernel with its own lock, harts that share memory without the A extension) defines them itself. Loads and stores of up to a
   word are single instructions and take no lock. The memory orders are not looked at: every operation is sequentially
   consistent, and only a relaxed load of up to a word is compiled without a call here.
   scripts/nfcxx-rv32.rb compiles this into the archive that every link gets. */
#include <stddef.h>
#include <stdint.h>

#ifdef __riscv_atomic
/* one word for all objects: amoswap, so that it needs no more than the Zaamo part of A */
static unsigned nfcxx_lock_word;
#endif

__attribute__((weak)) unsigned __nfcxx_atomic_lock(void)
{
  unsigned s;
  __asm__ volatile("csrrci %0, mstatus, 8" : "=r"(s) : : "memory"); /* first: no handler of this hart may want the word */
#ifdef __riscv_atomic
  unsigned held;
  do __asm__ volatile("amoswap.w.aq %0, %2, (%1)" : "=r"(held) : "r"(&nfcxx_lock_word), "r"(1u) : "memory"); while (held);
#endif
  return s & 8;
}
__attribute__((weak)) void __nfcxx_atomic_unlock(unsigned s)
{
#ifdef __riscv_atomic
  __asm__ volatile("amoswap.w.rl zero, zero, (%0)" : : "r"(&nfcxx_lock_word) : "memory");
#endif
  __asm__ volatile("csrs mstatus, %0" : : "r"(s) : "memory");
}

#define FENCE() __asm__ volatile("fence rw, rw" : : : "memory")
/* the fences: a program's own lock need not have them, and std::atomic_thread_fence comes here too (as an operation on a word
   of its own) */
#define LOCKED(body) do { FENCE(); unsigned s_ = __nfcxx_atomic_lock(); body; __nfcxx_atomic_unlock(s_); FENCE(); } while (0)
/* the builtins' own names cannot be defined in C: each function has its name from an asm label */
#define DEF(ret, fn, sym, ...) ret fn(__VA_ARGS__) __asm__(sym); ret fn(__VA_ARGS__)

#define OP(N, T, name, expr) \
  DEF(T, nf_fetch_##name##_##N, "__atomic_fetch_" #name "_" #N, volatile void *p, T v, int m) \
  { T old; (void)m; LOCKED(old = *(volatile T *)p; *(volatile T *)p = (T)(expr)); return old; } \
  DEF(T, nf_##name##_fetch_##N, "__atomic_" #name "_fetch_" #N, volatile void *p, T v, int m) \
  { T old, now; (void)m; LOCKED(old = *(volatile T *)p; now = (T)(expr); *(volatile T *)p = now); return now; }

/* up to a word: one access, between fences */
#define PLAIN(N, T) \
  DEF(T, nf_load_##N, "__atomic_load_" #N, const volatile void *p, int m) \
  { T v; (void)m; FENCE(); v = *(const volatile T *)p; FENCE(); return v; } \
  DEF(void, nf_store_##N, "__atomic_store_" #N, volatile void *p, T v, int m) \
  { (void)m; FENCE(); *(volatile T *)p = v; FENCE(); }
#define DOUBLE(N, T) \
  DEF(T, nf_load_##N, "__atomic_load_" #N, const volatile void *p, int m) \
  { T v; (void)m; LOCKED(v = *(const volatile T *)p); return v; } \
  DEF(void, nf_store_##N, "__atomic_store_" #N, volatile void *p, T v, int m) \
  { (void)m; LOCKED(*(volatile T *)p = v); }

/* libatomic's compare_exchange_N has no "weak" argument; the orders after "desired" are not looked at, so a caller that
   passes one more argument is served too */
#define RMW(N, T) \
  OP(N, T, add, old + v) OP(N, T, sub, old - v) OP(N, T, and, old & v) OP(N, T, or, old | v) OP(N, T, xor, old ^ v) \
  OP(N, T, nand, ~(old & v)) \
  DEF(T, nf_exchange_##N, "__atomic_exchange_" #N, volatile void *p, T v, int m) \
  { T old; (void)m; LOCKED(old = *(volatile T *)p; *(volatile T *)p = v); return old; } \
  DEF(_Bool, nf_cas_##N, "__atomic_compare_exchange_" #N, volatile void *p, void *expected, T desired) \
  { _Bool ok; LOCKED(T old = *(volatile T *)p; ok = old == *(T *)expected; if (ok) *(volatile T *)p = desired; else *(T *)expected = old); return ok; } \
  DEF(T, nf_vcas_##N, "__sync_val_compare_and_swap_" #N, volatile void *p, T expected, T desired) \
  { T old; LOCKED(old = *(volatile T *)p; if (old == expected) *(volatile T *)p = desired); return old; } \
  DEF(_Bool, nf_bcas_##N, "__sync_bool_compare_and_swap_" #N, volatile void *p, T expected, T desired) \
  { _Bool ok; LOCKED(ok = *(volatile T *)p == expected; if (ok) *(volatile T *)p = desired); return ok; } \
  DEF(T, nf_sadd_##N, "__sync_fetch_and_add_" #N, volatile void *p, T v) { return nf_fetch_add_##N(p, v, 5); } \
  DEF(T, nf_ssub_##N, "__sync_fetch_and_sub_" #N, volatile void *p, T v) { return nf_fetch_sub_##N(p, v, 5); } \
  DEF(T, nf_adds_##N, "__sync_add_and_fetch_" #N, volatile void *p, T v) { return nf_add_fetch_##N(p, v, 5); } \
  DEF(T, nf_subs_##N, "__sync_sub_and_fetch_" #N, volatile void *p, T v) { return nf_sub_fetch_##N(p, v, 5); } \
  DEF(T, nf_tas_##N, "__sync_lock_test_and_set_" #N, volatile void *p, T v) { return nf_exchange_##N(p, v, 5); }

PLAIN(1, uint8_t) PLAIN(2, uint16_t) PLAIN(4, uint32_t) DOUBLE(8, uint64_t)
RMW(1, uint8_t) RMW(2, uint16_t) RMW(4, uint32_t) RMW(8, uint64_t)

DEF(_Bool, nf_test_and_set, "__atomic_test_and_set", volatile void *p, int m)
{ _Bool old; (void)m; LOCKED(old = *(volatile char *)p != 0; *(volatile char *)p = 1); return old; }

/* objects of other sizes */
static void copy(volatile void *to, const volatile void *from, size_t n)
{
  size_t i;
  for (i = 0; i < n; i++) ((volatile char *)to)[i] = ((const volatile char *)from)[i];
}
DEF(void, nf_load, "__atomic_load", size_t n, const volatile void *p, void *ret, int m)
{ (void)m; LOCKED(copy(ret, p, n)); }
DEF(void, nf_store, "__atomic_store", size_t n, volatile void *p, void *val, int m)
{ (void)m; LOCKED(copy(p, val, n)); }
DEF(void, nf_exchange, "__atomic_exchange", size_t n, volatile void *p, void *val, void *ret, int m)
{
  size_t i;
  (void)m;
  LOCKED(for (i = 0; i < n; i++) { char c = ((char *)val)[i]; ((char *)ret)[i] = ((volatile char *)p)[i]; ((volatile char *)p)[i] = c; });
}
DEF(_Bool, nf_cas, "__atomic_compare_exchange", size_t n, volatile void *p, void *expected, void *desired)
{
  size_t i;
  _Bool ok = 1;
  LOCKED(for (i = 0; i < n; i++) ok &= ((volatile char *)p)[i] == ((char *)expected)[i];
         if (ok) copy(p, desired, n); else copy(expected, p, n));
  return ok;
}
DEF(_Bool, nf_is_lock_free, "__atomic_is_lock_free", size_t n, const volatile void *p)
{ (void)p; return n == 1 || n == 2 || n == 4; }

/* What the other helpers of the archive (be/nfcxx_ldrt.c) take from the C library, under names of their own: the archive is behind
   the program's libraries in the link. abort() is the program's when it has one. */
__attribute__((weak, optimize("no-tree-loop-distribute-patterns"))) void *__nfcxx_rt_memcpy(void *to, const void *from, __SIZE_TYPE__ n)
{
	unsigned char *d = to;
	const unsigned char *s = from;
	while (n--)
		*d++ = *s++;
	return to;
}

extern void abort(void) __attribute__((weak, noreturn));

__attribute__((weak, noreturn)) void __nfcxx_rt_abort(void)
{
	if (abort)
		abort();
	__builtin_trap();
}
