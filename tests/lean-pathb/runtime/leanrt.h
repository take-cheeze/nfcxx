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
  LEANRT_STRING = 7,
  LEANRT_WORLD = 8,
  LEANRT_RESULT_OK = 9,
  LEANRT_RESULT_ERROR = 10
};

/* The module's code, lowered: leanf_0 runs the module, leanf_K is the K-th LCNF FunDecl.
 * Declared by the driver; defined by the compiled IR, not by leanrt.c. */
void leanf_0(LO *ret, LO *args);

/* RC: every slot holds one owned reference (or UNBOUND); smalls need no
 * counting. leanrt_inc shares (caller keeps its ref, new owner takes one);
 * leanrt_dec releases, freeing heap objects at zero and cascading to their
 * children. leanrt_is_exclusive reports rc <= 1 for heap objects. */
void leanrt_inc(LO *o);
void leanrt_dec(LO *o);
/* Heap-only entry points for the inline tag test the lowering emits: the caller has checked the tag
 * (CTOR..STRING) and that the pointer is non-null. */
void leanrt_inc_heap(LO *o);
void leanrt_dec_heap(LO *o);
int leanrt_is_exclusive(LO *o);

/* Closures/pap: uniform function values. A closure is a heap object {rc, fn_id,
 * arity, ncaps, caps[]}; every function value (including a bare top-level
 * reference) is one. leanrt_apply unpacks and tail-calls the per-module
 * leanf_apply switch. Arity mismatch panics, like Lean. */
void leanrt_closure(LO *dst, long fn_id, long arity, long ncap);
void leanrt_capture(LO *dst, long i, LO *v);
void leanrt_apply(LO *dst, LO *fn, long nargs, LO *args);

/* World token + Result for IO actions. The token is unique per call; Result
 * carries the payload inline (small values and pointers alike, no inc). */
long leanrt_world_token(void);
void leanrt_io_monomsnow(LO *dst, LO *world);

/* Heap constructors: {rc, tag, nfields, fields...} with the LO holding the
 * pointer (CTOR tag). cstore/capture take ownership (inc + dec of any previous
 * value); freeing cascades to fields. cfield copies a field and incs it. */
void leanrt_ctor(LO *dst, long tag, long nfields);
void leanrt_cstore(LO *dst, long i, LO *v);
void leanrt_cinit(LO *dst, long i, LO *v); /* fresh field only: right after leanrt_ctor */
void leanrt_cfield(LO *dst, LO *src, long i);
void leanrt_ctag(LO *dst, LO *src);

/* Bignum fallback: small-Nat fast path is inline IR; overflow calls these (GMP). */
void leanrt_nat_add(LO *dst, LO *a, LO *b);
void leanrt_nat_sub(LO *dst, LO *a, LO *b);
void leanrt_nat_mul(LO *dst, LO *a, LO *b);
void leanrt_nat_div(LO *dst, LO *a, LO *b);
void leanrt_nat_mod(LO *dst, LO *a, LO *b);

/* Strings: immutable, rc-headed (header before the chars, like bignums).
 * Literals copy from the module string table; append concatenates.
 * Extern convention: (dst, argv) with argv[0..] the borrowed args. */
void leanrt_string_lit(LO *dst, const char *bytes, long len);
void leanrt_string_append(LO *dst, LO *argv);
void leanrt_string_push(LO *dst, LO *argv);

/* Bignum payload access for the driver: the mpz behind a BIGNUM LO (rc lives
 * in a header the driver must not touch). NULL when GMP is off or tag mismatches. */
const void *leanrt_bignum_mpz(const LO *o);

/* IO.print/println for String messages + IO.getEnv + IO.sleep: extern convention
 * (dst, argv). print/println/sleep return `Result.ok ((), world)`; getEnv
 * returns `Result.ok (some lit | none)`, threading the world for `bind`. */
void leanrt_io_print(LO *dst, LO *argv);
void leanrt_io_println(LO *dst, LO *argv);
void leanrt_io_getenv(LO *dst, LO *argv);
void leanrt_io_sleep(LO *dst, LO *argv);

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
int leanrt_call_try(long fn_id, LO *dst, LO *argv); /* lowered calls: note_call + tier_try in one call */
void leanrt_register_ops(long fn_id, const char *ops);

/* Panic: prints "panic: <msg>" on stderr and exits with 1, like Lean. */
void leanrt_panic(const char *msg);
void leanrt_check_unbound(LO *g, const char *name);
void leanrt_init_frame(LO *loc, long n);

#endif /* NFCXX_LEAN_LEANRT_H */
