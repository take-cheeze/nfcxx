/* The value and the helpers of the Lean LCNF Path B runtime (tools/lean/lean_lower.cpp lowers to these).
 * An LO is 16 bytes: a tag, then payload words a, b. Tags are LEANRT_* below; UNBOUND is 0, so zeroed memory is
 * an unbound definition. A SMALL_NAT holds a 63-bit Nat in a; BOOL holds 0 or 1 in a; BIGNUM holds a GMP mpz_t*
 * in a (allocated, refcounted). CTOR holds a tag in a and field count in b; CLOSURE holds a fn id in a and cap
 * count in b. */
#ifndef NFCXX_LEAN_LEANRT_H
#define NFCXX_LEAN_LEANRT_H

#include <stdint.h>

typedef struct LO {
  int64_t tag;
  int64_t a;
  int64_t b;
} LO;

enum {
  LEANRT_UNBOUND = 0,
  LEANRT_SMALL_NAT = 1,
  LEANRT_BOOL = 2,
  LEANRT_UNIT = 3,
  LEANRT_CTOR = 4,
  LEANRT_CLOSURE = 5,
  LEANRT_BIGNUM = 6,
  LEANRT_STRING = 7
};

/* The module's code, lowered: leanf_0 runs the module, leanf_K is the K-th LCNF FunDecl.
 * Declared by the driver; defined by the compiled IR, not by leanrt.c. */
void leanf_0(LO *ret, LO *args);

/* RC: explicit, emitted by the lowering around borrows; mirror of lean_inc/lean_dec. */
void leanrt_inc(LO *o);
void leanrt_dec(LO *o);
int leanrt_is_exclusive(LO *o);

/* Closures/pap: lowered from LCNF fun/jp values used as values. */
void leanrt_closure(LO *dst, long fn_id, long ncap);
void leanrt_capture(LO *dst, long i, LO *v);
void leanrt_pap(LO *dst, LO *fn, long nargs, LO *args);
void leanrt_apply(LO *dst, LO *fn, long nargs, LO *args);

/* Bignum fallback: small-Nat fast path is inline IR; overflow calls these (GMP). */
void leanrt_nat_add(LO *dst, LO *a, LO *b);
void leanrt_nat_sub(LO *dst, LO *a, LO *b);
void leanrt_nat_mul(LO *dst, LO *a, LO *b);
void leanrt_nat_div(LO *dst, LO *a, LO *b);
void leanrt_nat_mod(LO *dst, LO *a, LO *b);

/* Comparisons to a 0/1 small-Nat (inline fast path when both args are small). */
void leanrt_nat_eq(LO *dst, LO *a, LO *b);
void leanrt_nat_lt(LO *dst, LO *a, LO *b);

/* Tier dispatch (mirrors lib/ast tier_dispatch): calls go through leanrt_note_call +
 * leanrt_tier_try; a hot function is specialized to C (small-Nat fast path, entry tag
 * guards), compiled to a cached .so and dlopen'ed. Guard miss -> 0 -> generic runs.
 * LEANTIER=0 disables; LEANTIER_THRESHOLD sets the call count (default 2000);
 * LEANTIER_STATS=1 prints counters on stderr at exit. */
void leanrt_note_call(long fn_id);
int leanrt_tier_try(long fn_id, LO *dst, LO *argv);
void leanrt_register_ops(long fn_id, const char *ops);

/* Panic: prints "panic: <msg>" on stderr and exits with 1, like Lean. */
void leanrt_panic(const char *msg);
void leanrt_check_unbound(LO *g, const char *name);
void leanrt_init_frame(LO *loc, long n);

#endif /* NFCXX_LEAN_LEANRT_H */
