/* libatomic's and __sync's routines for one bare-metal CK803 core. CK803 has no atomic instructions and csky-elf-gcc no
 * libatomic: each operation runs with interrupts masked.
 *
 * Limits: atomic against interrupt handlers and tasks of this core only, not against another core or a DMA engine; it
 * needs supervisor mode (mfcr, psrclr, mtcr trap in user mode); it clears PSR.IE and FE and restores PSR; an NMI still interrupts; a generic-size operation masks
 * interrupts for the whole copy. A program that cannot mask this way (user mode, an RTOS lock) defines
 * nfcxx_atomic_lock and nfcxx_atomic_unlock itself. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

__attribute__((weak)) unsigned nfcxx_atomic_lock(void)
{
	unsigned psr;

	__asm__ volatile("mfcr %0, psr\n\tpsrclr ie, fe" : "=r"(psr) : : "memory");
	return psr;
}

__attribute__((weak)) void nfcxx_atomic_unlock(unsigned psr)
{
	__asm__ volatile("mtcr %0, psr" : : "r"(psr) : "memory");
}

/* NAME defines the symbol gcc calls: the names are its builtins', which C cannot redeclare */
#define EXPORT(ret, name, args) ret name##_impl args __asm__(#name); ret name##_impl args

#define LOCKED(body) do { unsigned l_ = nfcxx_atomic_lock(); body; nfcxx_atomic_unlock(l_); } while (0)

#define RMW(N, T, op, expr) \
	EXPORT(T, __atomic_fetch_##op##_##N, (volatile void *p, T v, int m)) \
	{ T o; (void)m; LOCKED(o = *(volatile T *)p; *(volatile T *)p = (T)(expr)); return o; } \
	EXPORT(T, __atomic_##op##_fetch_##N, (volatile void *p, T v, int m)) \
	{ T o, r; (void)m; LOCKED(o = *(volatile T *)p; r = (T)(expr); *(volatile T *)p = r); return r; } \
	EXPORT(T, __sync_fetch_and_##op##_##N, (volatile void *p, T v)) \
	{ T o; LOCKED(o = *(volatile T *)p; *(volatile T *)p = (T)(expr)); return o; } \
	EXPORT(T, __sync_##op##_and_fetch_##N, (volatile void *p, T v)) \
	{ T o, r; LOCKED(o = *(volatile T *)p; r = (T)(expr); *(volatile T *)p = r); return r; }

#define ALL(N, T) \
	EXPORT(T, __atomic_load_##N, (const volatile void *p, int m)) \
	{ T r; (void)m; LOCKED(r = *(const volatile T *)p); return r; } \
	EXPORT(void, __atomic_store_##N, (volatile void *p, T v, int m)) \
	{ (void)m; LOCKED(*(volatile T *)p = v); } \
	EXPORT(T, __atomic_exchange_##N, (volatile void *p, T v, int m)) \
	{ T o; (void)m; LOCKED(o = *(volatile T *)p; *(volatile T *)p = v); return o; } \
	EXPORT(_Bool, __atomic_compare_exchange_##N, (volatile void *p, void *e, T v, int s, int f)) \
	{ T o; _Bool ok; (void)s; (void)f; \
	  LOCKED(o = *(volatile T *)p; ok = o == *(T *)e; if (ok) *(volatile T *)p = v; else *(T *)e = o); return ok; } \
	EXPORT(T, __sync_val_compare_and_swap_##N, (volatile void *p, T e, T v)) \
	{ T o; LOCKED(o = *(volatile T *)p; if (o == e) *(volatile T *)p = v); return o; } \
	EXPORT(_Bool, __sync_bool_compare_and_swap_##N, (volatile void *p, T e, T v)) \
	{ _Bool ok; LOCKED(ok = *(volatile T *)p == e; if (ok) *(volatile T *)p = v); return ok; } \
	EXPORT(T, __sync_lock_test_and_set_##N, (volatile void *p, T v)) \
	{ T o; LOCKED(o = *(volatile T *)p; *(volatile T *)p = v); return o; } \
	EXPORT(void, __sync_lock_release_##N, (volatile void *p)) \
	{ LOCKED(*(volatile T *)p = 0); } \
	RMW(N, T, add, o + v) \
	RMW(N, T, sub, o - v) \
	RMW(N, T, and, o & v) \
	RMW(N, T, or, o | v) \
	RMW(N, T, xor, o ^ v) \
	RMW(N, T, nand, ~(o & v))

ALL(1, uint8_t)
ALL(2, uint16_t)
ALL(4, uint32_t)
ALL(8, uint64_t)

EXPORT(void, __atomic_load, (size_t n, const volatile void *p, void *r, int m))
{ (void)m; LOCKED(memcpy(r, (const void *)p, n)); }
EXPORT(void, __atomic_store, (size_t n, volatile void *p, void *v, int m))
{ (void)m; LOCKED(memcpy((void *)p, v, n)); }
EXPORT(void, __atomic_exchange, (size_t n, volatile void *p, void *v, void *r, int m))
{
	unsigned char *a = (unsigned char *)p, *b = v, *o = r, t;
	size_t i;

	(void)m;
	/* v and r may be the same object */
	LOCKED(for (i = 0; i < n; i++) { t = a[i]; a[i] = b[i]; o[i] = t; });
}
EXPORT(_Bool, __atomic_compare_exchange, (size_t n, volatile void *p, void *e, void *v, int s, int f))
{
	_Bool ok;

	(void)s;
	(void)f;
	LOCKED(ok = memcmp((const void *)p, e, n) == 0; if (ok) memcpy((void *)p, v, n); else memcpy(e, (const void *)p, n));
	return ok;
}
EXPORT(_Bool, __atomic_is_lock_free, (size_t n, const volatile void *p))
{ (void)n; (void)p; return 0; }
EXPORT(void, __sync_synchronize, (void))
{ __asm__ volatile("" : : : "memory"); }
