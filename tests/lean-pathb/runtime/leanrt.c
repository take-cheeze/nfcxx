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

void leanrt_inc(LO *o) { (void)o; }
void leanrt_dec(LO *o) { (void)o; }
int leanrt_is_exclusive(LO *o) {
  (void)o;
  return 1;
}

/* Closures: heap objects with a refcount (inc on capture; no dec yet, so they
 * leak like mpy's kept objects). leanf_apply is defined by the compiled module
 * (a switch on fn_id emitted by tools/lean/lean_lower). */
typedef struct Clo {
  int64_t rc;
  int64_t fn;
  int64_t arity;
  int64_t ncaps;
  LO caps[];
} Clo;

void leanrt_closure(LO *dst, long fn_id, long arity, long ncap) {
  if (ncap < 0 || arity < ncap) leanrt_panic("bad closure arity");
  Clo *c = malloc(sizeof(Clo) + (size_t)(ncap > 0 ? ncap : 1) * sizeof(LO));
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
  c->caps[i] = *v;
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
 * plus a flexible field array. Field stores inc (no dec: leak, documented). */
typedef struct Ctor {
  int64_t rc;
  int64_t tag;
  int64_t nfields;
  LO fields[];
} Ctor;

void leanrt_ctor(LO *dst, long tag, long nfields) {
  if (nfields < 0) leanrt_panic("bad constructor arity");
  Ctor *c = malloc(sizeof(Ctor) + (size_t)(nfields > 0 ? nfields : 1) * sizeof(LO));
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
  c->fields[i] = *v;
}

void leanrt_cfield(LO *dst, LO *src, long i) {
  Ctor *c = as_ctor(src, "projection of a non-constructor");
  if (i < 0 || i >= c->nfields) leanrt_panic("constructor field out of range");
  *dst = c->fields[i];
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
/* Bignum payload: a mpz_t* in a (allocated, refcounted coarsely: never freed in v0). */
static void to_mpz(mpz_t r, const LO *o) {
  if (o->tag == LEANRT_BIGNUM) {
    mpz_set(r, *(mpz_t *)o->a);
  } else {
    mpz_set_si(r, o->a);
  }
}

static void set_mpz(LO *dst, const mpz_t v) {
  if (mpz_fits_slong_p(v) && mpz_get_si(v) >= 0 && mpz_get_si(v) <= LEANRT_SMALL_MAX) {
    set_small(dst, mpz_get_si(v));
    return;
  }
  mpz_t *p = malloc(sizeof(mpz_t));
  if (!p) leanrt_panic("out of memory");
  mpz_init_set(*p, v);
  dst->tag = LEANRT_BIGNUM;
  dst->a = (int64_t)p;
  dst->b = 0;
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
static void nat_binop(LO *dst, const LO *a, const LO *b, char op) {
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

void leanrt_nat_add(LO *dst, LO *a, LO *b) { nat_binop(dst, a, b, '+'); }

void leanrt_nat_sub(LO *dst, LO *a, LO *b) { nat_binop(dst, a, b, '-'); }

void leanrt_nat_mul(LO *dst, LO *a, LO *b) { nat_binop(dst, a, b, '*'); }

void leanrt_nat_div(LO *dst, LO *a, LO *b) { nat_binop(dst, a, b, '/'); }

void leanrt_nat_mod(LO *dst, LO *a, LO *b) { nat_binop(dst, a, b, '%'); }

/* Set dst to the 0/1 small-Nat of (a OP b). Bignums compare by value (GMP);
 * anything non-numeric panics, like Lean. */
static void nat_cmp(LO *dst, const LO *a, const LO *b, char op) {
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

void leanrt_nat_eq(LO *dst, LO *a, LO *b) { nat_cmp(dst, a, b, '='); }

void leanrt_nat_lt(LO *dst, LO *a, LO *b) { nat_cmp(dst, a, b, '<'); }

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

void leanrt_init_frame(LO *loc, long n) {
  for (long i = 0; i < n; i++) {
    loc[i].tag = LEANRT_UNBOUND;
    loc[i].a = 0;
    loc[i].b = 0;
  }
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
 * (panic, like the generic); call/return unsupported -> -1 (no tier version). */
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
  EMIT("extern void leanrt_nat_add(LO*,LO*,LO*);\nextern void leanrt_nat_sub(LO*,LO*,LO*);\n");
  EMIT("extern void leanrt_nat_mul(LO*,LO*,LO*);\nextern void leanrt_nat_div(LO*,LO*,LO*);\n");
  EMIT("extern void leanrt_nat_mod(LO*,LO*,LO*);\nextern void leanrt_panic(const char*);\n");
  EMIT("int leanf_%ld_tier(LO*d,LO*g){LO s[%ld];int t[%ld];long i;\n", fn_id, nlocal > 0 ? nlocal : 1,
       nlocal > 0 ? nlocal : 1);
  EMIT("for(i=0;i<%ld;i++){if(g[i].tag!=1||g[i].a<0)return 0;s[i]=g[i];t[i]=1;}\n", nparam);
  EMIT("for(;i<%ld;i++){s[i].tag=0;s[i].a=0;s[i].b=0;t[i]=0;}\n", nlocal);
  // Parse each (op ...) line from the body.
  const char *p = body;
  char line[1024];
  while (*p) {
    size_t k = 0;
    while (*p && *p != '\n' && k + 1 < sizeof line) line[k++] = *p++;
    if (*p == '\n') p++;
    line[k] = 0;
    char op[16];
    long d = -1, a = -1, b = -1;
    if (sscanf(line, " ( %15[^ )]", op) != 1) return -1;
    if (!strcmp(op, "const")) {
      char extra[16] = "";
      long v = 0;
      if (sscanf(line, " ( const %ld %ld %15s", &d, &v, extra) < 2) return -1;
      if (d < 0 || d >= nlocal) return -1;
      if (!strcmp(extra, "bool")) EMIT("s[%ld].tag=2;s[%ld].a=%ld;s[%ld].b=0;t[%ld]=2;\n", d, d, v, d, d);
      else if (!strcmp(extra, "unit")) EMIT("s[%ld].tag=3;s[%ld].a=0;s[%ld].b=0;t[%ld]=3;\n", d, d, d, d);
      else EMIT("s[%ld].tag=1;s[%ld].a=%ld;s[%ld].b=0;t[%ld]=1;\n", d, d, v, d, d);
    } else if (!strcmp(op, "add") || !strcmp(op, "sub") || !strcmp(op, "mul") || !strcmp(op, "div") ||
               !strcmp(op, "mod")) {
      if (sscanf(line, " ( %*s %ld %ld %ld", &d, &a, &b) != 3) return -1;
      if (d < 0 || d >= nlocal || a < 0 || a >= nlocal || b < 0 || b >= nlocal) return -1;
      EMIT("{__int128 x=s[%ld].a,y=s[%ld].a,r;int ok=t[%ld]==1&&t[%ld]==1;\n", a, b, a, b);
      EMIT("if(ok){");
      if (!strcmp(op, "add")) EMIT("r=x+y;");
      else if (!strcmp(op, "sub")) EMIT("r=x-y;if(r<0)r=0;");
      else if (!strcmp(op, "mul")) EMIT("r=x*y;");
      else if (!strcmp(op, "div")) EMIT("if(y==0)leanrt_panic(\"division by zero\");r=x/y;");
      else EMIT("if(y==0)leanrt_panic(\"division by zero\");r=x%%y;");
      EMIT("if(r>=0&&r<=0x7FFFFFFFFFFFFFFFLL){s[%ld].tag=1;s[%ld].a=(long)r;s[%ld].b=0;t[%ld]=1;}\n", d, d, d, d);
      EMIT("else ok=0;}\n");
      EMIT("if(!ok){LO A=s[%ld],B=s[%ld];A.tag=t[%ld]==2?2:t[%ld]==3?3:(A.a<0?1:1);", a, b, a, a);
      EMIT("B.tag=t[%ld]==2?2:t[%ld]==3?3:(B.a<0?1:1);", b, b);
      EMIT("leanrt_nat_%s(&s[%ld],&A,&B);t[%ld]=(s[%ld].tag==1);}}\n", op, d, d, d);
    } else if (!strcmp(op, "return")) {
      if (sscanf(line, " ( return %ld", &d) != 1) return -1;
      if (d < 0 || d >= nlocal) return -1;
      EMIT("*d=s[%ld];return 1;}\n", d);
      return (int)n;
    } else {
      // call and anything else: no tier version (mirrors kMaxVersions giving up).
      return -1;
    }
  }
  return -1;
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

int leanrt_tier_try(long fn_id, LO *dst, LO *argv) {
  static int atexit_set = 0;
  if (!atexit_set) {
    atexit_set = 1;
    atexit(tier_stats);
  }
  if (!tier_enabled()) return 0;
  if (fn_id < 0 || fn_id >= LEAN_TIER_MAXFNS) return 0;
  if (g_tier[fn_id].nvers == 0) {
    if (g_tier[fn_id].calls < tier_threshold()) return 0;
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
