/* Lean LCNF Path B runtime: owns Lean value semantics (see leanrt.h).
 * Small Nat (63-bit, non-negative) is the inline fast path; anything wider goes
 * through GMP when available (LEANRT_HAVE_GMP, like BIGNUM=gmp in docs/notes/astro.md),
 * else wraps (BIGNUM=wrap). */
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "leanrt.h"

#ifdef LEANRT_HAVE_GMP
#include <gmp.h>
#endif

/* Heap layouts (rc first, like Lean). Defined up front: inc/dec/free below
 * need them, and capture/cstore/field need inc. */
typedef struct Clo {
  int64_t rc;
  int64_t fn;
  int64_t arity;
  int64_t ncaps;
  LO caps[];
} Clo;

typedef struct Ctor {
  int64_t rc;
  int64_t tag;
  int64_t nfields;
  LO fields[];
} Ctor;

/* RC: every slot holds one owned reference (or UNBOUND); small values need no
 * counting. inc shares (caller keeps its ref, new owner takes one); dec
 * releases, freeing heap objects at zero and cascading to their children.
 * Bignums carry their rc in a header before the mpz (LO has no room for it). */
typedef struct BigNum {
  int64_t rc;
#ifdef LEANRT_HAVE_GMP
  mpz_t v;
#endif
} BigNum;

/* Cell pools: constructor and closure cells with up to CELL_MAX_SLOTS LO slots come from per-size free
 * lists instead of malloc/free, which dominated allocation-heavy loops. The module runs on one thread
 * (driver.c), so the lists need no locking. Freed cells keep their memory for reuse. */
#define CELL_MAX_SLOTS 4
typedef struct FreeCell {
  struct FreeCell *next;
} FreeCell;
static FreeCell *g_free_ctor[CELL_MAX_SLOTS + 1];
static FreeCell *g_free_clo[CELL_MAX_SLOTS + 1];

static void *cell_alloc(FreeCell **lists, size_t bytes, size_t slots) {
  if (slots <= CELL_MAX_SLOTS && lists[slots]) {
    FreeCell *c = lists[slots];
    lists[slots] = c->next;
    return c;
  }
  return malloc(bytes);
}

static void cell_free(FreeCell **lists, void *p, size_t slots) {
  if (slots > CELL_MAX_SLOTS) {
    free(p);
    return;
  }
  FreeCell *c = p;
  c->next = lists[slots];
  lists[slots] = c;
}

/* Strings: rc header + NUL-terminated chars; LO holds the char* in a and the
 * length in b. Immutable: shared via inc, freed (chars + header) at zero. */
typedef struct StrHead {
  int64_t rc;
  char chars[];
} StrHead;

static const char *str_chars(const LO *o) { return (const char *)o->a; }

static StrHead *str_head(const char *p) { return (StrHead *)(p - sizeof(int64_t)); }

/* Heap tags are CTOR..STRING (4..7); everything else (small/unit/bool/world/result, UNBOUND) has no count.
 * The fast paths below only test the tag and the pointer, so a small value costs one compare; the
 * counting itself is out of line (cold for the common small case). */
#define LEANRT_IS_HEAP_TAG(t) ((uint64_t)((t) - LEANRT_CTOR) <= (uint64_t)(LEANRT_STRING - LEANRT_CTOR))

static void leanrt_free_obj(LO *o);

void leanrt_inc_heap(LO *o) {
  switch (o->tag) {
    case LEANRT_CTOR:
      ((Ctor *)o->a)->rc++;
      break;
    case LEANRT_CLOSURE:
      ((Clo *)o->a)->rc++;
      break;
    case LEANRT_BIGNUM:
      ((BigNum *)o->a)->rc++;
      break;
    case LEANRT_STRING:
      str_head(str_chars(o))->rc++;
      break;
  }
}

void leanrt_inc(LO *o) {
  if (LEANRT_IS_HEAP_TAG(o->tag) && o->a) leanrt_inc_heap(o);
}

void leanrt_dec_heap(LO *o) {
  int64_t *rcp;
  switch (o->tag) {
    case LEANRT_CTOR:
      rcp = &((Ctor *)o->a)->rc;
      break;
    case LEANRT_CLOSURE:
      rcp = &((Clo *)o->a)->rc;
      break;
    case LEANRT_BIGNUM:
      rcp = &((BigNum *)o->a)->rc;
      break;
    default:  // LEANRT_STRING
      rcp = &str_head(str_chars(o))->rc;
      break;
  }
  if (--(*rcp) == 0) leanrt_free_obj(o);
}

void leanrt_dec(LO *o) {
  if (LEANRT_IS_HEAP_TAG(o->tag) && o->a) leanrt_dec_heap(o);
}

static void leanrt_free_obj(LO *o) {
  if (o->tag == LEANRT_CTOR) {
    Ctor *c = (Ctor *)o->a;
    for (long i = 0; i < c->nfields; i++) leanrt_dec(&c->fields[i]);
    cell_free(g_free_ctor, c, c->nfields > 0 ? (size_t)c->nfields : 1);
  } else if (o->tag == LEANRT_CLOSURE) {
    Clo *c = (Clo *)o->a;
    for (long i = 0; i < c->ncaps; i++) leanrt_dec(&c->caps[i]);
    cell_free(g_free_clo, c, c->ncaps > 0 ? (size_t)c->ncaps : 1);
  } else if (o->tag == LEANRT_BIGNUM) {
#ifdef LEANRT_HAVE_GMP
    BigNum *b = (BigNum *)o->a;
    mpz_clear(b->v);
    free(b);
#else
    (void)o;
#endif
  } else if (o->tag == LEANRT_STRING) {
    free(str_head(str_chars(o)));
  }
  o->tag = LEANRT_UNBOUND;
  o->a = 0;
  o->b = 0;
}

int leanrt_is_exclusive(LO *o) {
  if (o->tag == LEANRT_CTOR && o->a) return ((Ctor *)o->a)->rc <= 1;
  if (o->tag == LEANRT_CLOSURE && o->a) return ((Clo *)o->a)->rc <= 1;
  if (o->tag == LEANRT_BIGNUM && o->a) return ((BigNum *)o->a)->rc <= 1;
  if (o->tag == LEANRT_STRING && o->a) return str_head(str_chars(o))->rc <= 1;
  return 1;
}

/* Strings: copy bytes into a fresh rc-headed buffer (immutable, shared).
 * `len` excludes the NUL; the stored copy is NUL-terminated for C use. */
void leanrt_string_lit(LO *dst, const char *bytes, long len) {
  if (!bytes || len < 0) leanrt_panic("bad string literal");
  StrHead *h = malloc(sizeof(StrHead) + (size_t)len + 1);
  if (!h) leanrt_panic("out of memory");
  h->rc = 1;
  memcpy(h->chars, bytes, (size_t)len);
  h->chars[len] = 0;
  dst->tag = LEANRT_STRING;
  dst->a = (int64_t)h->chars;
  dst->b = len;
}

/* String.push s c: append the UTF-8 encoding of the codepoint c (a small Nat holding a
 * Char's UInt32 value). Invalid codepoints (surrogates, > 0x10FFFF) are not reachable from a
 * Char and panic. */
void leanrt_string_push(LO *dst, LO *argv) {
  LO *a = &argv[0], *c = &argv[1];
  if (a->tag != LEANRT_STRING) leanrt_panic("push onto a non-String value");
  if (c->tag != LEANRT_SMALL_NAT || c->a < 0 || c->a > 0x10FFFF || (c->a >= 0xD800 && c->a <= 0xDFFF))
    leanrt_panic("push of a non-Char value");
  unsigned long cp = (unsigned long)c->a;
  char enc[4];
  int n;
  if (cp < 0x80) { enc[0] = (char)cp; n = 1; }
  else if (cp < 0x800) { enc[0] = (char)(0xC0 | (cp >> 6)); enc[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
  else if (cp < 0x10000) {
    enc[0] = (char)(0xE0 | (cp >> 12)); enc[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    enc[2] = (char)(0x80 | (cp & 0x3F)); n = 3;
  } else {
    enc[0] = (char)(0xF0 | (cp >> 18)); enc[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    enc[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); enc[3] = (char)(0x80 | (cp & 0x3F)); n = 4;
  }
  long la = a->b;
  StrHead *h = malloc(sizeof(StrHead) + (size_t)(la + n) + 1);
  if (!h) leanrt_panic("out of memory");
  h->rc = 1;
  memcpy(h->chars, str_chars(a), (size_t)la);
  memcpy(h->chars + la, enc, (size_t)n);
  h->chars[la + n] = 0;
  dst->tag = LEANRT_STRING;
  dst->a = (int64_t)h->chars;
  dst->b = la + n;
}

void leanrt_string_append(LO *dst, LO *argv) {
  LO *a = &argv[0], *b = &argv[1];
  if (a->tag != LEANRT_STRING || b->tag != LEANRT_STRING) leanrt_panic("append of a non-String value");
  long la = a->b, lb = b->b;
  StrHead *h = malloc(sizeof(StrHead) + (size_t)(la + lb) + 1);
  if (!h) leanrt_panic("out of memory");
  h->rc = 1;
  memcpy(h->chars, str_chars(a), (size_t)la);
  memcpy(h->chars + la, str_chars(b), (size_t)lb);
  h->chars[la + lb] = 0;
  dst->tag = LEANRT_STRING;
  dst->a = (int64_t)h->chars;
  dst->b = la + lb;
}

/* Build `EStateM.Result.ok (val, world)` (cidx 0, fields [value, world]). */
static void make_ok(LO *dst, LO *val, LO *world) {
  Ctor *c = malloc(sizeof(Ctor) + 2 * sizeof(LO));
  if (!c) leanrt_panic("out of memory");
  c->rc = 1;
  c->tag = 0;  // EStateM.Result.ok
  c->nfields = 2;
  c->fields[0] = *val;
  leanrt_inc(&c->fields[0]);
  c->fields[1] = *world;
  leanrt_inc(&c->fields[1]);
  dst->tag = LEANRT_CTOR;
  dst->a = (int64_t)c;
  dst->b = 0;
}

/* IO.print for String messages: prints (no newline), returns ok. */
void leanrt_io_print(LO *dst, LO *argv) {
  LO *msg = &argv[0], *world = &argv[1];
  if (msg->tag != LEANRT_STRING) leanrt_panic("print of a non-String value not lowered yet");
  fputs(str_chars(msg), stdout);
  LO unit = {LEANRT_UNIT, 0, 0};
  make_ok(dst, &unit, world);
}

/* IO.println for String messages: prints + newline, returns
 * `EStateM.Result.ok ((), world)` (cidx 0, fields [value, world]) so `bind`
 * sees success and threads the same world token through. Non-String messages
 * are refused loudly (ToString on other types is not lowered yet). */
void leanrt_io_println(LO *dst, LO *argv) {
  LO *msg = &argv[0], *world = &argv[1];
  if (msg->tag != LEANRT_STRING) leanrt_panic("println of a non-String value not lowered yet");
  fputs(str_chars(msg), stdout);
  fputc('\n', stdout);
  LO unit = {LEANRT_UNIT, 0, 0};
  make_ok(dst, &unit, world);
}

/* IO.sleep: sleep ms milliseconds (UInt32 payload, small-compatible), then
 * return `ok ((), world)`. Uses nanosleep; EINTR retries. */
void leanrt_io_sleep(LO *dst, LO *argv) {
  LO *ms = &argv[0], *world = &argv[1];
  if (ms->tag != LEANRT_SMALL_NAT || ms->a < 0) leanrt_panic("sleep of a non-Nat value not lowered yet");
  struct timespec ts;
  ts.tv_sec = (time_t)(ms->a / 1000);
  ts.tv_nsec = (long)((ms->a % 1000) * 1000000L);
  while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
  }
  LO unit = {LEANRT_UNIT, 0, 0};
  make_ok(dst, &unit, world);
}

/* IO.getEnv: lookup (no liftM — the wrapper produces an IO action directly).
 * Returns `ok (some lit)` or `ok none` (small 0), threading the world. */
void leanrt_io_getenv(LO *dst, LO *argv) {
  LO *name = &argv[0], *world = &argv[1];
  if (name->tag != LEANRT_STRING) leanrt_panic("getEnv of a non-String value not lowered yet");
  const char *v = getenv(str_chars(name));
  LO opt;
  if (!v) {
    opt.tag = LEANRT_SMALL_NAT;
    opt.a = 0;  // Option.none (nullary cidx 0)
    opt.b = 0;
  } else {
    LO lit;
    leanrt_string_lit(&lit, v, (long)strlen(v));
    Ctor *c = malloc(sizeof(Ctor) + sizeof(LO));
    if (!c) leanrt_panic("out of memory");
    c->rc = 1;
    c->tag = 1;  // Option.some
    c->nfields = 1;
    c->fields[0] = lit;
    opt.tag = LEANRT_CTOR;
    opt.a = (int64_t)c;
    opt.b = 0;
  }
  make_ok(dst, &opt, world);
  leanrt_dec(&opt);  // make_ok inc'd; drop our reference
}

/* Closures: heap objects with a refcount (inc on capture, above).
 * leanf_apply is defined by the compiled module (a switch on fn_id emitted
 * by tools/lean/lean_lower). */
void leanrt_closure(LO *dst, long fn_id, long arity, long ncap) {
  if (ncap < 0 || arity < ncap) leanrt_panic("bad closure arity");
  size_t slots = ncap > 0 ? (size_t)ncap : 1;
  Clo *c = cell_alloc(g_free_clo, sizeof(Clo) + slots * sizeof(LO), slots);
  if (!c) leanrt_panic("out of memory");
  c->rc = 1;
  c->fn = fn_id;
  c->arity = arity;
  c->ncaps = ncap;
  for (long i = 0; i < ncap; i++) {
    c->caps[i].tag = LEANRT_UNBOUND;
    c->caps[i].a = 0;
    c->caps[i].b = 0;
  }
  dst->tag = LEANRT_CLOSURE;
  dst->a = (int64_t)c;
  dst->b = 0;
}

void leanrt_capture(LO *dst, long i, LO *v) {
  if (dst->tag != LEANRT_CLOSURE) leanrt_panic("capture into a non-closure");
  Clo *c = (Clo *)dst->a;
  if (i < 0 || i >= c->ncaps) leanrt_panic("capture out of range");
  leanrt_dec(&c->caps[i]);  // release any previous value (UNBOUND is a no-op)
  c->caps[i] = *v;
  leanrt_inc(&c->caps[i]);  // the closure owns a reference now
}

void leanf_apply(long fn_id, LO *dst, LO *argv);

void leanrt_apply(LO *dst, LO *fn, long nargs, LO *args) {
  if (fn->tag != LEANRT_CLOSURE) leanrt_panic("apply of a non-closure value");
  Clo *c = (Clo *)fn->a;
  if (c->ncaps + nargs != c->arity)
    leanrt_panic("arity mismatch in function application");
  LO *full = malloc((size_t)c->arity * sizeof(LO));
  if (!full && c->arity > 0) leanrt_panic("out of memory");
  for (long i = 0; i < c->ncaps; i++) full[i] = c->caps[i];
  for (long i = 0; i < nargs; i++) full[c->ncaps + i] = args[i];
  leanf_apply(c->fn, dst, full);
  free(full);
}

/* World token: unique per call (a counter). Results carry the payload inline. */
static long g_world_next = 1;

long leanrt_world_token(void) { return g_world_next++; }

void leanrt_io_monomsnow(LO *dst, LO *world) {
  (void)world;
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  int64_t ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
  dst->tag = LEANRT_RESULT_OK;
  dst->a = ms;
  dst->b = 0;
}

/* Heap constructors for general inductives. Layout mirrors closures: a header
 * plus a flexible field array. Field stores take ownership (inc); freeing a
 * constructor decs its fields (cascade in leanrt_free_obj, above). */
void leanrt_ctor(LO *dst, long tag, long nfields) {
  if (nfields < 0) leanrt_panic("bad constructor arity");
  size_t slots = nfields > 0 ? (size_t)nfields : 1;
  Ctor *c = cell_alloc(g_free_ctor, sizeof(Ctor) + slots * sizeof(LO), slots);
  if (!c) leanrt_panic("out of memory");
  c->rc = 1;
  c->tag = tag;
  c->nfields = nfields;
  for (long i = 0; i < nfields; i++) {
    c->fields[i].tag = LEANRT_UNBOUND;
    c->fields[i].a = 0;
    c->fields[i].b = 0;
  }
  dst->tag = LEANRT_CTOR;
  dst->a = (int64_t)c;
  dst->b = 0;
}

static Ctor *as_ctor(const LO *o, const char *what) {
  if (o->tag != LEANRT_CTOR || o->a == 0) leanrt_panic(what);
  return (Ctor *)o->a;
}

void leanrt_cstore(LO *dst, long i, LO *v) {
  Ctor *c = as_ctor(dst, "store into a non-constructor");
  if (i < 0 || i >= c->nfields) leanrt_panic("constructor field out of range");
  leanrt_dec(&c->fields[i]);  // release any previous value (UNBOUND is a no-op)
  c->fields[i] = *v;
  leanrt_inc(&c->fields[i]);  // the constructor owns a reference now
}

/* Store into a field that is still UNBOUND: leanrt_ctor leaves every field UNBOUND, so the release of the
 * previous value that leanrt_cstore does is a no-op here. Only the lowering's constructor emission calls this,
 * right after leanrt_ctor. */
void leanrt_cinit(LO *dst, long i, LO *v) {
  Ctor *c = as_ctor(dst, "store into a non-constructor");
  if (i < 0 || i >= c->nfields) leanrt_panic("constructor field out of range");
  c->fields[i] = *v;
  leanrt_inc(&c->fields[i]);  // the constructor owns a reference now
}

void leanrt_cfield(LO *dst, LO *src, long i) {
  Ctor *c = as_ctor(src, "projection of a non-constructor");
  if (i < 0 || i >= c->nfields) leanrt_panic("constructor field out of range");
  *dst = c->fields[i];
  leanrt_inc(dst);  // the destination slot owns a reference now
}

void leanrt_ctag(LO *dst, LO *src) {
  /* Nullary constructors are small payloads (their cidx); fieldful ones live on
   * the heap. Either way the result is the constructor index as a small Nat. */
  int64_t tag;
  if (src->tag == LEANRT_CTOR) {
    if (src->a == 0) leanrt_panic("tag of a null constructor");
    tag = ((Ctor *)src->a)->tag;
  } else if (src->tag == LEANRT_SMALL_NAT) {
    tag = src->a;
  } else {
    leanrt_panic("tag of a non-constructor");
    tag = -1;
  }
  dst->tag = LEANRT_SMALL_NAT;
  dst->a = tag;
  dst->b = 0;
}

/* Small Nat: 63-bit non-negative payload in a. */
#define LEANRT_SMALL_MAX ((int64_t)0x7FFFFFFFFFFFFFFFLL)

static int small_nat(const LO *o, int64_t *v) {
  if (o->tag == LEANRT_SMALL_NAT && o->a >= 0) {
    *v = o->a;
    return 1;
  }
  return 0;
}

static void set_small(LO *dst, int64_t v) {
  dst->tag = LEANRT_SMALL_NAT;
  dst->a = v;
  dst->b = 0;
}

#ifdef LEANRT_HAVE_GMP
/* Bignum payload: a BigNum* (rc + mpz) in a, freed by leanrt_dec at zero. */
static void to_mpz(mpz_t r, const LO *o) {
  if (o->tag == LEANRT_BIGNUM) {
    mpz_set(r, ((BigNum *)o->a)->v);
  } else {
    mpz_set_si(r, o->a);
  }
}

static void set_mpz(LO *dst, const mpz_t v) {
  if (mpz_fits_slong_p(v) && mpz_get_si(v) >= 0 && mpz_get_si(v) <= LEANRT_SMALL_MAX) {
    set_small(dst, mpz_get_si(v));
    return;
  }
  BigNum *b = malloc(sizeof(BigNum));
  if (!b) leanrt_panic("out of memory");
  b->rc = 1;
  mpz_init_set(b->v, v);
  dst->tag = LEANRT_BIGNUM;
  dst->a = (int64_t)b;
  dst->b = 0;
}

const void *leanrt_bignum_mpz(const LO *o) {
#ifdef LEANRT_HAVE_GMP
  if (o->tag != LEANRT_BIGNUM || o->a == 0) return NULL;
  return ((const BigNum *)o->a)->v;
#else
  (void)o;
  return NULL;
#endif
}

static void nat_binop_gmp(LO *dst, const LO *a, const LO *b, char op) {
  mpz_t x, y, r;
  mpz_inits(x, y, r, NULL);
  to_mpz(x, a);
  to_mpz(y, b);
  switch (op) {
    case '+': mpz_add(r, x, y); break;
    case '-': mpz_sub(r, x, y); break;
    case '*': mpz_mul(r, x, y); break;
    case '/': mpz_tdiv_q(r, x, y); break;
    case '%': mpz_tdiv_r(r, x, y); break;
    default: leanrt_panic("bad bignum op");
  }
  if (mpz_sgn(r) < 0) leanrt_panic("negative Nat result");
  set_mpz(dst, r);
  mpz_clears(x, y, r, NULL);
}
#endif

/* add/sub/mul with the GMP/div-zero contract of Lean's Nat:
 * both small -> 128-bit checked fast path; else GMP (or wrap without it);
 * Nat subtraction saturates at 0; division/modulo by zero panics. */
__attribute__((noinline)) static void nat_binop(LO *dst, const LO *a, const LO *b, char op) {
  int64_t x, y;
  if (small_nat(a, &x) && small_nat(b, &y)) {
    __int128 r = 0;
    switch (op) {
      case '+': r = (__int128)x + y; break;
      case '-':
        set_small(dst, x >= y ? x - y : 0);
        return;
      case '*': r = (__int128)x * y; break;
      case '/':
        if (y == 0) leanrt_panic("division by zero");
        set_small(dst, x / y);
        return;
      case '%':
        if (y == 0) leanrt_panic("division by zero");
        set_small(dst, x % y);
        return;
      default: leanrt_panic("bad Nat op");
    }
    if (r <= LEANRT_SMALL_MAX) {
      set_small(dst, (int64_t)r);
      return;
    }
  } else if (op == '/' || op == '%') {
    int64_t yv = 0;
    if (small_nat(b, &yv) && yv == 0) leanrt_panic("division by zero");
  } else if (op == '-') {
    /* bignum Nat subtraction: saturate at 0 (compare first). */
#ifdef LEANRT_HAVE_GMP
    {
      mpz_t x, y;
      mpz_inits(x, y, NULL);
      to_mpz(x, a);
      to_mpz(y, b);
      if (mpz_cmp(x, y) < 0) {
        set_small(dst, 0);
      } else {
        mpz_t r;
        mpz_init(r);
        mpz_sub(r, x, y);
        set_mpz(dst, r);
        mpz_clear(r);
      }
      mpz_clears(x, y, NULL);
      return;
    }
#else
    set_small(dst, 0);
    return;
#endif
  }
#ifdef LEANRT_HAVE_GMP
  nat_binop_gmp(dst, a, b, op);
#else
  /* BIGNUM=wrap: reduce the 128-bit result mod 2^63. */
  int64_t xa = 0, xb = 0;
  small_nat(a, &xa);
  small_nat(b, &xb);
  __int128 r = 0;
  switch (op) {
    case '+': r = (__int128)xa + xb; break;
    case '*': r = (__int128)xa * xb; break;
    default: leanrt_panic("bignum result without GMP");
  }
  set_small(dst, (int64_t)(r & LEANRT_SMALL_MAX));
#endif
}

/* Exported entry points: both small operands take the inline path (operands are read before dst is
 * written, since dst may alias an argument); anything else goes to nat_binop, which keeps the
 * overflow, bignum and panic rules. */
void leanrt_nat_add(LO *dst, LO *a, LO *b) {
  int64_t x, y;
  if (small_nat(a, &x) && small_nat(b, &y) && y <= LEANRT_SMALL_MAX - x) {
    set_small(dst, x + y);
    return;
  }
  nat_binop(dst, a, b, '+');
}

void leanrt_nat_sub(LO *dst, LO *a, LO *b) {
  int64_t x, y;
  if (small_nat(a, &x) && small_nat(b, &y)) {
    set_small(dst, x >= y ? x - y : 0);
    return;
  }
  nat_binop(dst, a, b, '-');
}

void leanrt_nat_mul(LO *dst, LO *a, LO *b) {
  int64_t x, y, r;
  if (small_nat(a, &x) && small_nat(b, &y) && !__builtin_mul_overflow(x, y, &r) && r <= LEANRT_SMALL_MAX) {
    set_small(dst, r);
    return;
  }
  nat_binop(dst, a, b, '*');
}

void leanrt_nat_div(LO *dst, LO *a, LO *b) {
  int64_t x, y;
  if (small_nat(a, &x) && small_nat(b, &y) && y != 0) {
    set_small(dst, x / y);
    return;
  }
  nat_binop(dst, a, b, '/');
}

void leanrt_nat_mod(LO *dst, LO *a, LO *b) {
  int64_t x, y;
  if (small_nat(a, &x) && small_nat(b, &y) && y != 0) {
    set_small(dst, x % y);
    return;
  }
  nat_binop(dst, a, b, '%');
}

/* Set dst to the 0/1 small-Nat of (a OP b). Bignums compare by value (GMP);
 * anything non-numeric panics, like Lean. */
__attribute__((noinline)) static void nat_cmp(LO *dst, const LO *a, const LO *b, char op) {
  int64_t x, y;
  int r;
  if (small_nat(a, &x) && small_nat(b, &y)) {
    r = op == '=' ? (x == y) : (x < y);
  } else {
#ifdef LEANRT_HAVE_GMP
    mpz_t gx, gy;
    mpz_inits(gx, gy, NULL);
    if (a->tag == LEANRT_SMALL_NAT || a->tag == LEANRT_BIGNUM) to_mpz(gx, a);
    else leanrt_panic("comparison on a non-Nat value");
    if (b->tag == LEANRT_SMALL_NAT || b->tag == LEANRT_BIGNUM) to_mpz(gy, b);
    else leanrt_panic("comparison on a non-Nat value");
    int c = mpz_cmp(gx, gy);
    r = op == '=' ? (c == 0) : (c < 0);
    mpz_clears(gx, gy, NULL);
#else
    leanrt_panic("bignum comparison without GMP");
    r = 0;
#endif
  }
  set_small(dst, r ? 1 : 0);
}

void leanrt_nat_eq(LO *dst, LO *a, LO *b) {
  int64_t x, y;
  if (small_nat(a, &x) && small_nat(b, &y)) {
    set_small(dst, x == y);
    return;
  }
  nat_cmp(dst, a, b, '=');
}

void leanrt_nat_lt(LO *dst, LO *a, LO *b) {
  int64_t x, y;
  if (small_nat(a, &x) && small_nat(b, &y)) {
    set_small(dst, x < y);
    return;
  }
  nat_cmp(dst, a, b, '<');
}

void leanrt_panic(const char *msg) {
  fprintf(stderr, "panic: %s\n", msg);
  exit(1);
}

void leanrt_check_unbound(LO *g, const char *name) {
  if (g->tag == LEANRT_UNBOUND) {
    fprintf(stderr, "panic: unbound definition '%s'\n", name);
    exit(1);
  }
}

/* UNBOUND is tag 0 and the payload words are 0, so an all-zero LO is an unbound slot. */
void leanrt_init_frame(LO *loc, long n) {
  if (n > 0) memset(loc, 0, (size_t)n * sizeof(LO));
}

/* Tier: specialize a hot fun to C with inlined small-Nat fast paths.
 * Mirrors lib/ast/nfcast_tier.cpp: count -> compile (hash/dlopen cache) ->
 * entry guards -> fallback. Guards: every param small-Nat; a miss returns 0
 * and the generic leanf_F runs. Overflow inside the body bails to the generic
 * leanrt_nat_* helpers (same GMP semantics), so the tier never miscompiles. */

#define LEAN_TIER_MAXFNS 256
#define LEAN_TIER_MAXVERS 4

typedef int (*tier_fn_t)(LO *dst, LO *argv);

static struct {
  long calls;
  const char *ops;     // "NPARAM NLOCAL\n" + dump S-expr lines (owned copy)
  tier_fn_t vers[LEAN_TIER_MAXVERS];
  void *handles[LEAN_TIER_MAXVERS];
  int nvers;
  long retry_at;       // backoff, mirrors nfcast retry_at
  int rejects;
} g_tier[LEAN_TIER_MAXFNS];

static long g_tier_compiled = 0, g_tier_cache_hits = 0, g_tier_guard_misses = 0, g_tier_aborts = 0;
static int g_tier_stats_done = 0;

static long g_tier_threshold_cache = -1;
static int g_tier_enabled_cache = -1;

static long tier_threshold(void) {
  if (g_tier_threshold_cache < 0) {
    const char *e = getenv("LEANTIER_THRESHOLD");
    g_tier_threshold_cache = (e && *e) ? atol(e) : 2000;
  }
  return g_tier_threshold_cache;
}

static int tier_enabled(void) {
  if (g_tier_enabled_cache < 0) {
    const char *e = getenv("LEANTIER");
    g_tier_enabled_cache = (e && (*e == '0' || *e == 'n' || *e == 'N')) ? 0 : 1;
  }
  return g_tier_enabled_cache;
}

static void tier_stats(void) {
  if (g_tier_stats_done) return;
  g_tier_stats_done = 1;
  if (!getenv("LEANTIER_STATS")) return;
  fprintf(stderr, "lean-tier: compiled=%ld cache_hits=%ld guard_misses=%ld aborts=%ld\n", g_tier_compiled,
          g_tier_cache_hits, g_tier_guard_misses, g_tier_aborts);
}

void leanrt_register_ops(long fn_id, const char *ops) {
  if (fn_id < 0 || fn_id >= LEAN_TIER_MAXFNS) return;
  if (g_tier[fn_id].ops == ops) return;  // same string constant: already registered
  free((void *)g_tier[fn_id].ops);
  size_t n = strlen(ops) + 1;
  char *copy = malloc(n);
  if (!copy) leanrt_panic("out of memory");
  memcpy(copy, ops, n);
  g_tier[fn_id].ops = copy;
}

void leanrt_note_call(long fn_id) {
  if (fn_id < 0 || fn_id >= LEAN_TIER_MAXFNS) return;
  g_tier[fn_id].calls++;
}

/* FNV-1a x2, like nfceval build::hash_hex. */
static void tier_hash(const char *s, char out[33]) {
  unsigned long long a = 1469598103934665603ULL, b = 0x9e3779b97f4a7c15ULL;
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    a = (a ^ c) * 1099511628211ULL;
    b = (b ^ (c + 31u)) * 1099511628211ULL;
    b ^= b >> 29;
  }
  snprintf(out, 33, "%016llx%016llx", a, b);
}

static int tier_mkdirp(char *d) {
  for (char *p = d + 1; *p; p++) {
    if (*p == '/') {
      *p = 0;
      if (mkdir(d, 0700) != 0 && errno != EEXIST) return -1;
      *p = '/';
    }
  }
  if (mkdir(d, 0700) != 0 && errno != EEXIST) return -1;
  return 0;
}

/* Codegen: one fun's ops -> C with hoisted small-Nat fast paths.
 * Slots are C locals sN (tag in stN): const materializes both; add/sub/mul use
 * __int128 with a SMALL_MAX check, else the generic helper; div/mod check zero
 * (panic, like the generic). Control flow (if/switch/loop/goto/label/break/
 * continue), copy, and calls to boxed leanf_F are supported; heap ops
 * (pap/apply/extern/ctor/proj/ctag/str/world/tagof) refuse a tier version.
 * RC mirrors the generic path (entry incs, dec-before-write, exit decs) so
 * tiered code frees exactly like generic code. */
typedef struct TierTok {
  int kind; /* 0=lparen 1=rparen 2=atom 3=string */
  char text[64];
} TierTok;

static int tier_lex(const char *p, TierTok *toks, int cap) {
  int n = 0;
  while (*p) {
    if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
      p++;
      continue;
    }
    if (n >= cap) return -1;
    if (*p == '(') {
      toks[n++].kind = 0;
      p++;
    } else if (*p == ')') {
      toks[n++].kind = 1;
      p++;
    } else if (*p == '"') {
      p++;
      size_t k = 0;
      while (*p && *p != '"' && k + 1 < sizeof toks[0].text) toks[n].text[k++] = *p++;
      toks[n].text[k] = 0;
      if (*p == '"') p++;
      toks[n].kind = 3;
      n++;
    } else {
      size_t k = 0;
      while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && *p != '(' && *p != ')' &&
             k + 1 < sizeof toks[0].text)
        toks[n].text[k++] = *p++;
      toks[n].text[k] = 0;
      toks[n].kind = 2;
      n++;
    }
  }
  return n;
}

typedef struct TierCtx {
  char *src;
  size_t cap;
  size_t n;
  long nlocal;
  long fn_id;
  int lab;
  int failed;
  /* loop context stack for break/continue (goto-based loops, matching the
   * generic lowering where continue runs step first). */
  int loop_exit[16];
  int loop_step[16];
  int loop_depth;
  int sw_depth; /* inside a C switch: break is C break, not goto exit */
} TierCtx;

#define TEMIT(c, ...)                                                                                         \
  do {                                                                                                        \
    int w = snprintf((c)->src + (c)->n, (c)->n < (c)->cap ? (c)->cap - (c)->n : 0, __VA_ARGS__);               \
    if (w < 0 || (c)->n + (size_t)w >= (c)->cap) (c)->failed = 1;                                             \
    else (c)->n += (size_t)w;                                                                                 \
  } while (0)

/* Recursive tier emitter over the tokenized dump. Returns the position after
 * the form, or -1 on refuse. Heap ops (pap/apply/extern/ctor/proj/ctag/str/
 * world/tagof) refuse: the C tier cannot provide their RC/heap semantics
 * cheaply (ub bails identically); control flow, copy, calls, and Nat ops emit. */
static int tier_emit_ops(TierCtx *c, TierTok *toks, int ntok, int pos);
static int tier_emit_branch(TierCtx *c, TierTok *toks, int ntok, int pos, const char *name);

static long tier_tok_long(TierTok *toks, int ntok, int *pos) {
  if (*pos >= ntok || toks[*pos].kind != 2) return -2;
  char *e = NULL;
  long v = strtol(toks[*pos].text, &e, 0);
  if (e == toks[*pos].text || *e) return -2;
  (*pos)++;
  return v;
}

static int tier_expect(TierTok *toks, int ntok, int *pos, int kind) {
  if (*pos >= ntok || toks[*pos].kind != kind) return -1;
  (*pos)++;
  return 0;
}

static int tier_slot_ok(TierCtx *c, long s) { return s >= 0 && s < c->nlocal; }

/* (dec s) before overwrite, mirroring the generic path (frees old bignums). */
static void tier_dec(TierCtx *c, long d) { TEMIT(c, "leanrt_dec(&s[%ld]);\n", d); }

static int tier_emit_ops(TierCtx *c, TierTok *toks, int ntok, int pos) {
  while (pos < ntok) {
    if (toks[pos].kind == 1) return pos + 1; /* ')' closes the enclosing list */
    if (tier_expect(toks, ntok, &pos, 0) < 0) return -1; /* '(' */
    if (pos >= ntok || toks[pos].kind != 2) return -1;
    const char *op = toks[pos++].text;
    if (!strcmp(op, "const")) {
      long d = tier_tok_long(toks, ntok, &pos);
      long v = tier_tok_long(toks, ntok, &pos);
      if (d == -2 || v == -2 || !tier_slot_ok(c, d)) return -1;
      /* optional trailing bool/unit marker */
      int is_bool = 0, is_unit = 0;
      if (pos < ntok && toks[pos].kind == 2) {
        if (!strcmp(toks[pos].text, "bool")) {
          is_bool = 1;
          pos++;
        } else if (!strcmp(toks[pos].text, "unit")) {
          is_unit = 1;
          pos++;
        }
      }
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      tier_dec(c, d);
      if (is_bool) TEMIT(c, "s[%ld].tag=2;s[%ld].a=%ld;s[%ld].b=0;t[%ld]=2;\n", d, d, v, d, d);
      else if (is_unit) TEMIT(c, "s[%ld].tag=3;s[%ld].a=0;s[%ld].b=0;t[%ld]=3;\n", d, d, d, d);
      else TEMIT(c, "s[%ld].tag=1;s[%ld].a=%ld;s[%ld].b=0;t[%ld]=1;\n", d, d, v, d, d);
    } else if (!strcmp(op, "add") || !strcmp(op, "sub") || !strcmp(op, "mul") || !strcmp(op, "div") ||
               !strcmp(op, "mod") || !strcmp(op, "eq") || !strcmp(op, "lt")) {
      long d = tier_tok_long(toks, ntok, &pos);
      long a = tier_tok_long(toks, ntok, &pos);
      long b = tier_tok_long(toks, ntok, &pos);
      if (d == -2 || a == -2 || b == -2) return -1;
      if (!tier_slot_ok(c, d) || !tier_slot_ok(c, a) || !tier_slot_ok(c, b)) return -1;
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      tier_dec(c, d);
      if (!strcmp(op, "eq") || !strcmp(op, "lt")) {
        TEMIT(c, "{long x=s[%ld].a,y=s[%ld].a;int ok=t[%ld]==1&&t[%ld]==1;\n", a, b, a, b);
        TEMIT(c, "if(ok){s[%ld].tag=1;s[%ld].a=(x%sy)?1:0;s[%ld].b=0;t[%ld]=1;}\n", d, d,
              !strcmp(op, "eq") ? "=" : "<", d, d);
        TEMIT(c, "else{LO A=s[%ld],B=s[%ld];leanrt_nat_%s(&s[%ld],&A,&B);t[%ld]=(s[%ld].tag==1);}}\n", a, b, op,
              d, d, d);
      } else {
        TEMIT(c, "{__int128 x=s[%ld].a,y=s[%ld].a,r;int ok=t[%ld]==1&&t[%ld]==1;\n", a, b, a, b);
        TEMIT(c, "if(ok){");
        if (!strcmp(op, "add")) TEMIT(c, "r=x+y;");
        else if (!strcmp(op, "sub")) TEMIT(c, "r=x-y;if(r<0)r=0;");
        else if (!strcmp(op, "mul")) TEMIT(c, "r=x*y;");
        else if (!strcmp(op, "div")) TEMIT(c, "if(y==0)leanrt_panic(\"division by zero\");r=x/y;");
        else TEMIT(c, "if(y==0)leanrt_panic(\"division by zero\");r=x%%y;");
        TEMIT(c, "if(r>=0&&r<=0x7FFFFFFFFFFFFFFFLL){s[%ld].tag=1;s[%ld].a=(long)r;s[%ld].b=0;t[%ld]=1;}\n", d,
              d, d, d);
        TEMIT(c, "else ok=0;}\n");
        TEMIT(c, "if(!ok){LO A=s[%ld],B=s[%ld];leanrt_nat_%s(&s[%ld],&A,&B);t[%ld]=(s[%ld].tag==1);}}\n", a,
              b, op, d, d, d);
      }
    } else if (!strcmp(op, "call")) {
      long d = tier_tok_long(toks, ntok, &pos);
      long f = tier_tok_long(toks, ntok, &pos);
      if (d == -2 || f == -2) return -1;
      if (!tier_slot_ok(c, d) || f < 0 || f >= 256) return -1;
      /* collect args (may include -1 erased dummies) */
      long args[64];
      int nargs = 0;
      while (pos < ntok && toks[pos].kind == 2) {
        if (nargs >= 64) return -1;
        long v = tier_tok_long(toks, ntok, &pos);
        if (v == -2 && strcmp(toks[pos - 1].text, "-1")) return -1;
        args[nargs++] = v;
      }
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      /* argv borrows from s[] (valid for the call); callee owns via entry incs. */
      tier_dec(c, d);
      TEMIT(c, "{LO av[%d];for(long k=0;k<%d;k++){long q;}\n", nargs > 0 ? nargs : 1, nargs);
      TEMIT(c, "for(long k=0;k<%d;k++)av[k].tag=0,av[k].a=0,av[k].b=0;\n", nargs);
      for (int i = 0; i < nargs; i++) {
        if (args[i] < 0) {
          TEMIT(c, "av[%d].tag=1;av[%d].a=0;av[%d].b=0;\n", i, i, i);
        } else {
          if (!tier_slot_ok(c, args[i])) return -1;
          TEMIT(c, "av[%d]=s[%ld];\n", i, args[i]);
        }
      }
      TEMIT(c, "leanrt_note_call(%ld);leanf_%ld(&s[%ld],av);t[%ld]=(s[%ld].tag==1&&s[%ld].a>=0);}\n", f, f,
            d, d, d, d);
    } else if (!strcmp(op, "return")) {
      long d = tier_tok_long(toks, ntok, &pos);
      if (d == -2 || !tier_slot_ok(c, d)) return -1;
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      /* Ownership moves to the caller: inc, then release every other slot.
       * No closing brace here: tier_gen closes the function once at the end
       * (returns may nest inside arms; trailing code after them parses but
       * never runs). */
      TEMIT(c, "*d=s[%ld];leanrt_inc(d);for(i=0;i<%ld;i++){if(i!=%ld)leanrt_dec(&s[i]);}return 1;\n", d,
            c->nlocal, d);
    } else if (!strcmp(op, "copy")) {
      long d = tier_tok_long(toks, ntok, &pos);
      long s0 = tier_tok_long(toks, ntok, &pos);
      if (d == -2 || s0 == -2 || !tier_slot_ok(c, d) || !tier_slot_ok(c, s0)) return -1;
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      if (d != s0) {
        tier_dec(c, d);
        TEMIT(c, "s[%ld]=s[%ld];leanrt_inc(&s[%ld]);\n", d, s0, d);
      }
    } else if (!strcmp(op, "inc")) {
      long d = tier_tok_long(toks, ntok, &pos);
      if (d == -2 || !tier_slot_ok(c, d)) return -1;
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      TEMIT(c, "leanrt_inc(&s[%ld]);\n", d);
    } else if (!strcmp(op, "dec")) {
      long d = tier_tok_long(toks, ntok, &pos);
      if (d == -2 || !tier_slot_ok(c, d)) return -1;
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      TEMIT(c, "leanrt_dec(&s[%ld]);\n", d);
    } else if (!strcmp(op, "if")) {
      long cond = tier_tok_long(toks, ntok, &pos);
      if (cond == -2 || !tier_slot_ok(c, cond)) return -1;
      /* (if C (then T...) [(else E...)]). Match generic semantics: trap on
       * non-small conditions (the generic emits an unreachable guard). */
      TEMIT(c, "{if(s[%ld].tag!=1)leanrt_panic(\"tier: non-small if\");if(s[%ld].a){\n", cond, cond);
      pos = tier_emit_branch(c, toks, ntok, pos, "then");
      if (pos < 0) return -1;
      if (pos < ntok && toks[pos].kind == 0) {
        /* peek (else ...): check without consuming */
        int save = pos + 1;
        if (save < ntok && toks[save].kind == 2 && !strcmp(toks[save].text, "else")) {
          TEMIT(c, "}else{\n");
          pos = tier_emit_branch(c, toks, ntok, pos, "else");
          if (pos < 0) return -1;
        }
      }
      TEMIT(c, "}}\n");
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
    } else if (!strcmp(op, "switch")) {
      long v = tier_tok_long(toks, ntok, &pos);
      if (v == -2 || !tier_slot_ok(c, v)) return -1;
      /* (switch V (body (case (const long K) OPS...)... [(default OPS...)])).
       * C switch with fallthrough (no breaks), matching the dump's C semantics.
       * Tag-guarded like the generic path (non-small scrutinee traps). */
      if (tier_expect(toks, ntok, &pos, 0) < 0) return -1; /* (body */
      if (pos >= ntok || toks[pos].kind != 2 || strcmp(toks[pos].text, "body")) return -1;
      pos++;
      TEMIT(c, "{long sv;if(s[%ld].tag!=1)leanrt_panic(\"tier: non-small switch\");sv=s[%ld].a;\n", v, v);
      TEMIT(c, "switch(sv){\n");
      c->sw_depth++;
      while (pos < ntok && toks[pos].kind == 0) {
        pos++; /* '(' */
        if (pos >= ntok || toks[pos].kind != 2) {
          c->sw_depth--;
          return -1;
        }
        if (!strcmp(toks[pos].text, "case")) {
          pos++;
          /* K is (const long K) */
          if (tier_expect(toks, ntok, &pos, 0) < 0) {
            c->sw_depth--;
            return -1;
          }
          if (pos >= ntok || toks[pos].kind != 2 || strcmp(toks[pos].text, "const")) {
            c->sw_depth--;
            return -1;
          }
          pos++;
          if (pos >= ntok || toks[pos].kind != 2 || strcmp(toks[pos].text, "long")) {
            c->sw_depth--;
            return -1;
          }
          pos++;
          long kv = tier_tok_long(toks, ntok, &pos);
          if (kv == -2) {
            c->sw_depth--;
            return -1;
          }
          if (tier_expect(toks, ntok, &pos, 1) < 0) {
            c->sw_depth--;
            return -1;
          }
          TEMIT(c, "case %ld:{\n", kv);
          pos = tier_emit_ops(c, toks, ntok, pos);
          if (pos < 0) {
            c->sw_depth--;
            return -1;
          }
          TEMIT(c, "}\n");
        } else if (!strcmp(toks[pos].text, "default")) {
          pos++;
          TEMIT(c, "default:{\n");
          pos = tier_emit_ops(c, toks, ntok, pos);
          if (pos < 0) {
            c->sw_depth--;
            return -1;
          }
          TEMIT(c, "}\n");
        } else {
          c->sw_depth--;
          return -1;
        }
      }
      c->sw_depth--;
      TEMIT(c, "}}\n");
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1; /* ) body */
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1; /* ) switch */
    } else if (!strcmp(op, "loop")) {
      /* (loop (body B...) (step S...)) -> head:{B} step:{S} goto head.
       * continue jumps to step (runs step, then loops), like the generic path. */
      if (c->loop_depth >= 16) return -1;
      int my = c->lab++;
      c->loop_exit[c->loop_depth] = my;
      c->loop_step[c->loop_depth] = my;
      c->loop_depth++;
      TEMIT(c, "head_%d:{\n", my);
      pos = tier_emit_branch(c, toks, ntok, pos, "body");
      if (pos < 0) {
        c->loop_depth--;
        return -1;
      }
      TEMIT(c, "}\nstep_%d:{\n", my);
      pos = tier_emit_branch(c, toks, ntok, pos, "step");
      if (pos < 0) {
        c->loop_depth--;
        return -1;
      }
      TEMIT(c, "}\ngoto head_%d;\nexit_%d:;\n", my, my);
      c->loop_depth--;
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
    } else if (!strcmp(op, "goto")) {
      long l = tier_tok_long(toks, ntok, &pos);
      if (l == -2) return -1;
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      TEMIT(c, "goto l_%ld;\n", l);
    } else if (!strcmp(op, "label")) {
      long l = tier_tok_long(toks, ntok, &pos);
      if (l == -2) return -1;
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      TEMIT(c, "l_%ld:;\n", l);
    } else if (!strcmp(op, "break")) {
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      /* In a C switch: C break (exits switch). Else: exit innermost loop. */
      if (c->sw_depth > 0) {
        TEMIT(c, "break;\n");
      } else {
        if (c->loop_depth <= 0) return -1;
        TEMIT(c, "goto exit_%d;\n", c->loop_exit[c->loop_depth - 1]);
      }
    } else if (!strcmp(op, "continue")) {
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      /* Runs step first (generic semantics), so jump to step, not head. */
      if (c->loop_depth <= 0) return -1;
      TEMIT(c, "goto step_%d;\n", c->loop_step[c->loop_depth - 1]);
    } else if (!strcmp(op, "unreachable")) {
      /* Traps like the generic path (fires only on broken invariants). */
      if (tier_expect(toks, ntok, &pos, 1) < 0) return -1;
      TEMIT(c, "leanrt_panic(\"tier: unreachable\");\n");
    } else {
      /* pap/apply/extern/ctor/proj/ctag/str/world/tagof: refuse. */
      return -1;
    }
    if (c->failed) return -1;
  }
  return pos;
}

/* Emit a named branch: (NAME OPS...) — consumes through the closing paren. */
static int tier_emit_branch(TierCtx *c, TierTok *toks, int ntok, int pos, const char *name) {
  if (tier_expect(toks, ntok, &pos, 0) < 0) return -1;
  if (pos >= ntok || toks[pos].kind != 2 || strcmp(toks[pos].text, name)) return -1;
  pos++;
  pos = tier_emit_ops(c, toks, ntok, pos);
  return pos;
}

static int tier_gen(const char *ops, long fn_id, char *src, size_t cap) {
  long nparam = 0, nlocal = 0;
  if (sscanf(ops, "%ld %ld", &nparam, &nlocal) != 2) return -1;
  const char *body = strchr(ops, '\n');
  if (!body) return -1;
  body++;
  size_t n = 0;
#define EMIT(...)                                                                                             \
  do {                                                                                                        \
    int w = snprintf(src + n, n < cap ? cap - n : 0, __VA_ARGS__);                                             \
    if (w < 0 || n + (size_t)w >= cap) return -1;                                                             \
    n += (size_t)w;                                                                                           \
  } while (0)
  EMIT("#include <stdint.h>\ntypedef struct LO{int64_t tag,a,b;}LO;\n");
  EMIT("extern void leanrt_inc(LO*);extern void leanrt_dec(LO*);\n");
  EMIT("extern void leanrt_nat_add(LO*,LO*,LO*);\nextern void leanrt_nat_sub(LO*,LO*,LO*);\n");
  EMIT("extern void leanrt_nat_mul(LO*,LO*,LO*);\nextern void leanrt_nat_div(LO*,LO*,LO*);\n");
  EMIT("extern void leanrt_nat_mod(LO*,LO*,LO*);\nextern void leanrt_nat_eq(LO*,LO*,LO*);\n");
  EMIT("extern void leanrt_nat_lt(LO*,LO*,LO*);\nextern void leanrt_panic(const char*);\n");
  EMIT("extern void leanrt_note_call(long);\nextern int leanrt_tier_try(long,LO*,LO*);\n");
  EMIT("extern void leanrt_register_ops(long,const char*);\n");
  for (long k = 0; k < 256; k++) EMIT("extern void leanf_%ld(LO*,LO*);\n", k);
  EMIT("int leanf_%ld_tier(LO*d,LO*g){LO s[%ld];int t[%ld];long i;\n", fn_id, nlocal > 0 ? nlocal : 1,
       nlocal > 0 ? nlocal : 1);
  // Entry guard: all params small-Nat, else miss to generic. This also means
  // entry copies need no incs (smalls); bignums allocated mid-tier are owned
  // by their slots and released by dec-before-write/exit decs.
  EMIT("for(i=0;i<%ld;i++){if(g[i].tag!=1||g[i].a<0)return 0;s[i]=g[i];t[i]=1;}\n", nparam);
  EMIT("for(;i<%ld;i++){s[i].tag=0;s[i].a=0;s[i].b=0;t[i]=0;}\n", nlocal);
  TierTok toks[4096];
  int ntok = tier_lex(body, toks, 4096);
  if (ntok < 0) return -1;
  TierCtx ctx;
  ctx.src = src; ctx.cap = cap; ctx.n = n;
  ctx.nlocal = nlocal; ctx.fn_id = fn_id; ctx.lab = 0; ctx.failed = 0;
  ctx.loop_depth = 0; ctx.sw_depth = 0;
  int end = tier_emit_ops(&ctx, toks, ntok, 0);
  if (end < 0 || ctx.failed) return -1;
  /* Close the tier function (emission may have returned early from nested
   * positions; the C return inside is unreachable here but harmless). */
  n = ctx.n;
  {
    int w = snprintf(src + n, n < cap ? cap - n : 0, "}\n");
    if (w < 0 || n + (size_t)w >= cap) return -1;
    n += (size_t)w;
  }
  return (int)n;
#undef EMIT
}

static int tier_compile(long fn_id) {
  const char *ops = g_tier[fn_id].ops;
  if (!ops) return -1;
  char src[65536];
  if (tier_gen(ops, fn_id, src, sizeof src) < 0) return -1;
  char hex[33];
  tier_hash(src, hex);
  const char *tmp = getenv("TMPDIR");
  char dir[512], cfile[560], sofile[560], logfile[560];
  snprintf(dir, sizeof dir, "%s/lean-tier-%u", tmp && *tmp ? tmp : "/tmp", (unsigned)getuid());
  if (tier_mkdirp(dir) != 0) return -1;
  snprintf(cfile, sizeof cfile, "%s/t-%s.c", dir, hex);
  snprintf(sofile, sizeof sofile, "%s/t-%s.so", dir, hex);
  snprintf(logfile, sizeof logfile, "%s/t-%s.log", dir, hex);
  struct stat st;
  void *h = NULL;
  tier_fn_t fn = NULL;
  const char *sym = NULL;
  char symbuf[64];
  snprintf(symbuf, sizeof symbuf, "leanf_%ld_tier", fn_id);
  sym = symbuf;
  if (stat(sofile, &st) == 0) {
    const char *e = NULL;
    h = dlopen(sofile, RTLD_NOW | RTLD_LOCAL);
    if (h) fn = (tier_fn_t)dlsym(h, sym);
    if (!fn) {
      if (h) dlclose(h);
      h = NULL;
      e = dlerror();
      (void)e;
    } else {
      g_tier_cache_hits++;
    }
  }
  if (!fn) {
    FILE *f = fopen(cfile, "wb");
    if (!f) return -1;
    size_t w = fwrite(src, 1, strlen(src), f);
    fclose(f);
    if (w != strlen(src)) return -1;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
      int fd = open(logfile, O_WRONLY | O_CREAT | O_TRUNC, 0600);
      if (fd >= 0) {
        dup2(fd, 1);
        dup2(fd, 2);
      }
      execlp("cc", "cc", "-O2", "-shared", "-fPIC", "-o", sofile, cfile, (char *)NULL);
      _exit(127);
    }
    int ws = 0;
    while (waitpid(pid, &ws, 0) < 0 && errno == EINTR) {
    }
    if (!WIFEXITED(ws) || WEXITSTATUS(ws) != 0) {
      g_tier_aborts++;
      return -1;
    }
    h = dlopen(sofile, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
      g_tier_aborts++;
      return -1;
    }
    fn = (tier_fn_t)dlsym(h, sym);
    if (!fn) {
      dlclose(h);
      g_tier_aborts++;
      return -1;
    }
    g_tier_compiled++;
  }
  if (g_tier[fn_id].nvers >= LEAN_TIER_MAXVERS) {
    dlclose(h);
    return -1;
  }
  g_tier[fn_id].vers[g_tier[fn_id].nvers] = fn;
  g_tier[fn_id].handles[g_tier[fn_id].nvers] = h;
  g_tier[fn_id].nvers++;
  return 0;
}

/* Registers the stats line once, on the first tier entry (hot or cold). */
static void tier_arm_stats(void) {
  static int atexit_set = 0;
  if (!atexit_set) {
    atexit_set = 1;
    atexit(tier_stats);
  }
}

int leanrt_tier_try(long fn_id, LO *dst, LO *argv) {
  tier_arm_stats();
  if (fn_id < 0 || fn_id >= LEAN_TIER_MAXFNS) return 0;
  /* Common case on every boxed call: no version yet and not hot. Test that before the enable check. */
  if (g_tier[fn_id].nvers == 0 && g_tier[fn_id].calls < tier_threshold()) return 0;
  if (!tier_enabled()) return 0;
  if (g_tier[fn_id].nvers == 0) {
    if (g_tier[fn_id].rejects >= 3) return 0;  // dead, mirrors kMaxRejects
    if (tier_compile(fn_id) != 0) {
      g_tier[fn_id].rejects++;
      g_tier[fn_id].calls = 0;
      return 0;
    }
  }
  for (int v = 0; v < g_tier[fn_id].nvers; v++) {
    int r = g_tier[fn_id].vers[v](dst, argv);
    if (r) return 1;
  }
  g_tier_guard_misses++;
  return 0;
}

/* One call per boxed call from the lowered IR: count it, then try the tier. Same result as
 * leanrt_note_call followed by leanrt_tier_try, with one call crossing into the runtime. */
int leanrt_call_try(long fn_id, LO *dst, LO *argv) {
  tier_arm_stats();
  if (fn_id < 0 || fn_id >= LEAN_TIER_MAXFNS) return 0;
  g_tier[fn_id].calls++;
  /* Cold function (no version, below the threshold): the common case, decided here without a second call. */
  if (g_tier[fn_id].nvers == 0 && (g_tier[fn_id].calls < tier_threshold() || g_tier[fn_id].rejects >= 3))
    return 0;  /* dead functions (three rejections, kMaxRejects) are refused in tier_try too */
  return leanrt_tier_try(fn_id, dst, argv);
}
