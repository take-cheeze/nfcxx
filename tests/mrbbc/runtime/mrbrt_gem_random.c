/* mrbrt_gem_random.c: the builtins of mruby-random (Random, Kernel#rand and srand, Array#shuffle and sample), a part of
 * the runtime (mrbrt_internal.h). mrbrt.c #includes it; with -DMRBBC_SEPARATE_GEMS=1 it is an object of its own, which
 * a build without the gem leaves out. */
#include "mrbrt_internal.h"

/* ---- Random, Kernel#rand and srand, Array#shuffle and sample ----
 * CRuby's generator: MT19937 (mt19937.c), seeded as CRuby's rand_init does (an Integer seed of one 32-bit word, its
 * absolute value, is init_genrand's; a longer one init_by_array's of its words, the lowest first, without a top word of 1),
 * so a seeded Random (Random.new(seed), Kernel#srand(seed)) gives CRuby's numbers: rand(n) is limited_rand's masked
 * retry, a Float genrand_res53 (an inclusive Float range int_pair_to_real_inclusive), and shuffle and sample draw as
 * array.c's RAND_UPTO does. The default generator is seeded from the clock when first used (CRuby reads the system's
 * entropy; only the numbers' properties hold). A Random is an instance of the builtin class Random whose hidden ivar "mt" is
 * a String holding its state and "seed" its seed. Bignum bounds and seeds raise NotImplementedError. */
#define MT_N 624
#define MT_M 397
typedef struct MtState { uint32_t s[MT_N]; int i; } MtState;
static MtState *mt_default;
static int64_t mt_default_seed;
static int mt_default_ready;

static void mt_init_genrand(MtState *m, uint32_t seed) {
  int j;
  m->s[0] = seed;
  for (j = 1; j < MT_N; j++) m->s[j] = 1812433253u * (m->s[j - 1] ^ (m->s[j - 1] >> 30)) + (uint32_t)j;
  m->i = MT_N;
}

static void mt_init_by_array(MtState *m, const uint32_t *key, int len) {
  int i = 1, j = 0, k;
  mt_init_genrand(m, 19650218u);
  for (k = MT_N > len ? MT_N : len; k; k--) {
    m->s[i] = (m->s[i] ^ ((m->s[i - 1] ^ (m->s[i - 1] >> 30)) * 1664525u)) + key[j] + (uint32_t)j;
    i++;
    j++;
    if (i >= MT_N) { m->s[0] = m->s[MT_N - 1]; i = 1; }
    if (j >= len) j = 0;
  }
  for (k = MT_N - 1; k; k--) {
    m->s[i] = (m->s[i] ^ ((m->s[i - 1] ^ (m->s[i - 1] >> 30)) * 1566083941u)) - (uint32_t)i;
    i++;
    if (i >= MT_N) { m->s[0] = m->s[MT_N - 1]; i = 1; }
  }
  m->s[0] = 0x80000000u;
  m->i = MT_N;
}

static uint32_t mt_next(MtState *m) {
  uint32_t y;
  if (m->i >= MT_N) {
    int k;
    for (k = 0; k < MT_N; k++) {
      y = (m->s[k] & 0x80000000u) | (m->s[(k + 1) % MT_N] & 0x7fffffffu);
      m->s[k] = m->s[(k + MT_M) % MT_N] ^ (y >> 1) ^ ((y & 1u) ? 0x9908b0dfu : 0u);
    }
    m->i = 0;
  }
  y = m->s[m->i++];
  y ^= y >> 11;
  y ^= (y << 7) & 0x9d2c5680u;
  y ^= (y << 15) & 0xefc60000u;
  y ^= y >> 18;
  return y;
}

static void mt_seed(MtState *m, int64_t seed) {
  uint64_t a = seed < 0 ? (uint64_t)0 - (uint64_t)seed : (uint64_t)seed;
  if (a <= 0xffffffffu) {
    mt_init_genrand(m, (uint32_t)a);
  } else {
    uint32_t key[2];
    key[0] = (uint32_t)a;
    key[1] = (uint32_t)(a >> 32);
    mt_init_by_array(m, key, key[1] == 1 ? 1 : 2);
  }
}

/* a value in 0..limit (limited_rand: the words under the limit's mask, drawn again while past the limit) */
static uint64_t mt_limited(MtState *m, uint64_t limit) {
  uint64_t mask = limit, v;
  int i;
  if (limit == 0) return 0;
  mask |= mask >> 1; mask |= mask >> 2; mask |= mask >> 4; mask |= mask >> 8; mask |= mask >> 16; mask |= mask >> 32;
retry:
  v = 0;
  for (i = 1; i >= 0; i--) {
    if ((mask >> (i * 32)) & 0xffffffffu) {
      v |= (uint64_t)mt_next(m) << (i * 32);
      v &= mask;
      if (limit < v) goto retry;
    }
  }
  return v;
}

/* [0, 1): genrand_res53 */
static double mt_real(MtState *m) {
  uint32_t a = mt_next(m) >> 5, b = mt_next(m) >> 6;
  return (a * 67108864.0 + b) * (1.0 / 9007199254740992.0);
}

/* [0, 1]: int_pair_to_real_inclusive, ((a << 32 | b) * (2**53 + 1)) >> 64 scaled by 2**-53, without 128-bit arithmetic */
static double mt_real_incl(MtState *m) {
  uint32_t a = mt_next(m), b = mt_next(m);
  uint64_t x = ((uint64_t)a << 32) | b, lo = x << 53, hi = x >> 11, sum = lo + x;
  return ldexp((double)(hi + (sum < lo)), -53);
}

static MtState *mt_of_default(void) {
  if (!mt_default) {
    mt_default = (MtState *)calloc(1, sizeof *mt_default);
    if (!mt_default) mrbbc_raise("NoMemoryError", "out of memory");
  }
  if (!mt_default_ready) {
    mt_default_seed = (int64_t)time(NULL) ^ ((int64_t)clock() << 20) ^ (int64_t)(uintptr_t)mt_default;
    if (mt_default_seed < 0) mt_default_seed = -mt_default_seed;
    mt_seed(mt_default, mt_default_seed);
    mt_default_ready = 1;
  }
  return mt_default;
}

/* whether the default generator has been seeded (the world image refuses a boot that drew from it or seeded it) */
RT_SHARED int random_default_used(void) { return mt_default_ready || mt_default_seed != 0; }

static int random_object(const MV *v) { return tag_of(v) == MRBBC_OBJ && obj_of(v)->cls == builtin_cls(BC_RANDOM); }

/* the state of a generator value: a Random's, or the default one for the Random class, Kernel and nil */
static MtState *mt_of(const MV *gen) {
  if (random_object(gen)) {
    MV st;
    mrbbc_getiv(&st, gen, "mt");
    if (tag_of(&st) != MRBBC_STR || str_of(&st)->len != (long)sizeof(MtState))
      mrbbc_raise("NotImplementedError", "a Random without its state is not lowered yet");
    return (MtState *)(void *)str_of(&st)->p;
  }
  return mt_of_default();
}

static int64_t seed_arg(const MV *v) {
  if (tag_of(v) == MRBBC_FLT) {
    double d = flt_of(v);
    if (d != d || d >= 9.2e18 || d <= -9.2e18) mrbbc_raise("NotImplementedError", "a Bignum seed is not lowered yet");
    return (int64_t)d;
  }
  if (tag_of(v) == MRBBC_BIG) mrbbc_raise("NotImplementedError", "a Bignum seed is not lowered yet");
  if (tag_of(v) != MRBBC_INT) {
    char msg[160];
    snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(v));
    mrbbc_raise("TypeError", msg);
  }
  return int_of(v);
}

/* Random.new([seed]): obj[1] is the seed (none: one from the default generator, as CRuby makes a new one) */
RT_SHARED void random_init(const MV *obj, long argc, long kw) {
  MV roots[2];
  MrbbcGCFrame frame;
  int64_t seed;
  if (kw != 0 || argc > 1) {
    char msg[96];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..1)", argc + (kw != 0));
    mrbbc_raise("ArgumentError", msg);
  }
  seed = argc == 1 ? seed_arg(&obj[1]) : (int64_t)(mt_limited(mt_of_default(), ((uint64_t)1 << 62) - 1));
  mrbbc_gc_enter(&frame, roots, 2);
  mv_store_counted(&roots[0], *obj);
  mv_store_counted(&roots[1], new_str_value("", 0));
  mrbbc_str_resize(&roots[1], (long)sizeof(MtState));
  mt_seed((MtState *)(void *)str_of(&roots[1])->p, seed);
  mrbbc_setiv(&roots[0], "mt", &roots[1]);
  mv_store_counted(&roots[1], int_value(seed));
  mrbbc_setiv(&roots[0], "seed", &roots[1]);
  mrbbc_gc_leave(&frame);
}

static void random_invalid(const MV *v) __attribute__((noreturn));
static void random_invalid(const MV *v) {
  char msg[200];
  Buf b = BUF_INIT;
  inspect_value(&b, v);
  snprintf(msg, sizeof msg, "invalid argument - %.*s", (int)(b.n < 150 ? b.n : 150), b.p ? b.p : "");
  buf_release(&b);
  mrbbc_raise("ArgumentError", msg);
}

/* rand of a generator: none (or nil for Kernel's) a Float in [0, 1); an Integer n, 0...n (Kernel's: its absolute value, and
 * 0 is a Float); a Float x, [0, x) (Kernel's: its Integer part, as rb_f_rand converts it); a Range of Integers or Floats,
 * a value in it. kernel is Kernel#rand's laxer checks (Random's: ArgumentError "invalid argument"). */
static void random_rand(MV *dst, MtState *m, const MV *args, long nargs, int kernel) {
  const MV *a = nargs >= 1 ? &args[0] : NULL;
  if (nargs > 1) {
    char msg[96];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..1)", nargs);
    mrbbc_raise("ArgumentError", msg);
  }
  if (a == NULL || (kernel && tag_of(a) == MRBBC_NIL)) {
    mv_store_counted(dst, flt_value(mt_real(m)));
    return;
  }
  if (tag_of(a) == MRBBC_RANGE) {
    const MRange *r = (const MRange *)ptr_of(a);
    if (tag_of(&r->first) == MRBBC_INT && tag_of(&r->last) == MRBBC_INT) {
      int64_t lo = int_of(&r->first), hi = int_of(&r->last) - (r->exclude ? 1 : 0);
      if (hi < lo) {
        if (kernel) mv_store_counted(dst, nil_value());
        else random_invalid(a);
        return;
      }
      mv_store_counted(dst, int_value(lo + (int64_t)mt_limited(m, (uint64_t)(hi - lo))));
      return;
    }
    if ((tag_of(&r->first) == MRBBC_INT || tag_of(&r->first) == MRBBC_FLT) &&
        (tag_of(&r->last) == MRBBC_INT || tag_of(&r->last) == MRBBC_FLT)) {
      double lo = num_double(&r->first), max = num_double(&r->last) - lo;
      if (isinf(max) || isnan(max)) mrbbc_raise("NotImplementedError", "rand of an infinite Float Range is not lowered yet");
      if (max > 0.0) {
        mv_store_counted(dst, flt_value(lo + (r->exclude ? mt_real(m) : mt_real_incl(m)) * max));
      } else if (max == 0.0 && !r->exclude) {
        mv_store_counted(dst, flt_value(lo + 0.0));
      } else if (kernel) {
        mv_store_counted(dst, nil_value());
      } else {
        random_invalid(a);
      }
      return;
    }
    mrbbc_raise("NotImplementedError", "rand of a Range of these values is not lowered yet");
  }
  if (tag_of(a) == MRBBC_FLT && !kernel) {
    double max = flt_of(a);
    if (!(max > 0.0) || isinf(max)) random_invalid(a);
    mv_store_counted(dst, flt_value(mt_real(m) * max));
    return;
  }
  if (tag_of(a) == MRBBC_INT || tag_of(a) == MRBBC_FLT) {
    int64_t n;
    if (tag_of(a) == MRBBC_FLT) {
      double d = flt_of(a);
      if (d != d || d >= 9.2e18 || d <= -9.2e18) mrbbc_raise("NotImplementedError", "a Bignum bound of rand is not lowered yet");
      n = (int64_t)d;
    } else {
      n = int_of(a);
    }
    if (n < 0 && kernel) n = -n;
    if (n <= 0) {
      if (kernel) mv_store_counted(dst, flt_value(mt_real(m)));
      else random_invalid(a);
      return;
    }
    mv_store_counted(dst, int_value((int64_t)mt_limited(m, (uint64_t)n - 1)));
    return;
  }
  if (tag_of(a) == MRBBC_BIG) mrbbc_raise("NotImplementedError", "a Bignum bound of rand is not lowered yet");
  if (kernel) {
    char msg[160];
    snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(a));
    mrbbc_raise("TypeError", msg);
  }
  random_invalid(a);
}

/* the random: keyword of shuffle and sample (key nil: none): a Random, or the Random class or Kernel for the default */
static MtState *random_kw(const MV *key, const MV *val) {
  if (tag_of(key) == MRBBC_NIL) return mt_of_default();
  if (tag_of(key) != MRBBC_SYM || strcmp(sym_of(key), "random") != 0) {
    char msg[300];
    Buf b = BUF_INIT;
    inspect_value(&b, key);
    snprintf(msg, sizeof msg, "unknown keyword: %.*s", (int)(b.n < 200 ? b.n : 200), b.p ? b.p : "");
    buf_release(&b);
    mrbbc_raise("ArgumentError", msg);
  }
  if (random_object(val) || (tag_of(val) == MRBBC_CLS && (cls_of(val) == builtin_cls(BC_RANDOM) || cls_of(val) == kernel_module())))
    return mt_of(val);
  mrbbc_raise("NotImplementedError", "a random: generator that is not a Random is not lowered yet");
}

/* RAND_UPTO(max) of array.c: 0...max */
static long rand_upto(MtState *m, long max) { return (long)mt_limited(m, (uint64_t)(max - 1)); }

void mrbbc_random(MV *dst, const MV *recv, const MV *args, long nargs, const MV *key, const MV *val, int which) {
  switch (which) {
    case MRBBC_RND_KERNEL_RAND:
      random_rand(dst, mt_of_default(), args, nargs, 1);
      return;
    case MRBBC_RND_RAND:
      /* recv.rand: a Random, the Random class (its default generator, with Random#rand's checks), or Kernel */
      if (random_object(recv) || (tag_of(recv) == MRBBC_CLS && cls_of(recv) == builtin_cls(BC_RANDOM))) {
        random_rand(dst, mt_of(recv), args, nargs, 0);
        return;
      }
      if (tag_of(recv) == MRBBC_CLS && cls_of(recv) == kernel_module()) {
        random_rand(dst, mt_of_default(), args, nargs, 1);
        return;
      }
      no_method("rand", recv);
    case MRBBC_RND_SRAND:
    case MRBBC_RND_KERNEL_SRAND: {
      /* Kernel#srand([seed]) and Random.srand: the default generator seeded again; the previous seed is the value */
      int64_t old;
      if (nargs > 1) {
        char msg[96];
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..1)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      if (which == MRBBC_RND_SRAND && !(tag_of(recv) == MRBBC_CLS && (cls_of(recv) == builtin_cls(BC_RANDOM) || cls_of(recv) == kernel_module())))
        no_method("srand", recv);
      MtState *m = mt_of_default();
      old = mt_default_seed;
      mt_default_seed = nargs == 1 ? seed_arg(&args[0]) : (int64_t)mt_limited(m, ((uint64_t)1 << 62) - 1);
      mt_seed(m, mt_default_seed);
      mv_store_counted(dst, int_value(old));
      return;
    }
    case MRBBC_RND_SEED:
      if (!random_object(recv)) no_method("seed", recv);
      mrbbc_getiv(dst, recv, "seed");
      return;
    case MRBBC_RND_SHUFFLE:
    case MRBBC_RND_SHUFFLE_BANG: {
      /* array.c's shuffle!: from the last position down, each swapped with one at or before it */
      MtState *m;
      MV out;
      long i;
      int mark;
      if (tag_of(recv) != MRBBC_ARY) no_method(which == MRBBC_RND_SHUFFLE ? "shuffle" : "shuffle!", recv);
      if (nargs != 0) {
        char msg[96];
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      m = random_kw(key, val);
      if (which == MRBBC_RND_SHUFFLE_BANG) {
        check_mutable(recv);
        out = *recv;
      } else {
        out = new_ary_value(ary_of(recv)->len);
        mark = gc_protect(&out);
        for (i = 0; i < ary_of(recv)->len; i++) mrbbc_ary_push(&out, &ary_of(recv)->items[i]);
        gc_unprotect(mark);
      }
      for (i = ary_of(&out)->len; i;) {
        long j = rand_upto(m, i--);
        MV t = ary_of(&out)->items[i];
        ary_of(&out)->items[i] = ary_of(&out)->items[j];
        ary_of(&out)->items[j] = t;
      }
      mv_store_counted(dst, out);
      return;
    }
    case MRBBC_RND_SAMPLE: {
      /* array.c's sample: one element (nil for an empty Array), or n distinct positions drawn as it draws them (1, 2 and
       * 3 by their own formulas, up to 10 into a sorted list, more by a partial Fisher-Yates shuffle) */
      MtState *m;
      const MAry *a;
      long len, n, i, j, k;
      MV out;
      int mark;
      if (tag_of(recv) != MRBBC_ARY) no_method("sample", recv);
      if (nargs > 1) {
        char msg[96];
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..1)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      m = random_kw(key, val);
      a = ary_of(recv);
      len = a->len;
      if (nargs == 0) {
        if (len == 0) mv_store_counted(dst, nil_value());
        else mv_store_counted(dst, a->items[len == 1 ? 0 : rand_upto(m, len)]);
        return;
      }
      if (tag_of(&args[0]) != MRBBC_INT) {
        char msg[160];
        snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(&args[0]));
        mrbbc_raise("TypeError", msg);
      }
      n = (long)int_of(&args[0]);
      if (n < 0) mrbbc_raise("ArgumentError", "negative sample number");
      if (n > len) n = len;
      out = new_ary_value(n);
      mark = gc_protect(&out);
      if (n <= 3) {
        long idx[3];
        if (n >= 1) idx[0] = rand_upto(m, len);
        if (n >= 2) {
          j = rand_upto(m, len - 1);
          if (n == 2) {
            if (j >= idx[0]) j++;
            idx[1] = j;
          } else {
            long l = j, g = idx[0];
            k = rand_upto(m, len - 2);
            if (j >= idx[0]) { l = idx[0]; g = ++j; }
            if (k >= l && (++k >= g)) ++k;
            idx[1] = j;
            idx[2] = k;
          }
        }
        for (i = 0; i < n; i++) mrbbc_ary_push(&out, &ary_of(recv)->items[idx[i]]);
      } else if (n <= 10) {
        long idx[10], sorted[10], left = len;
        sorted[0] = idx[0] = rand_upto(m, left);
        for (i = 1; i < n; i++) {
          k = rand_upto(m, --left);
          for (j = 0; j < i; ++j) {
            if (k < sorted[j]) break;
            ++k;
          }
          memmove(&sorted[j + 1], &sorted[j], sizeof sorted[0] * (size_t)(i - j));
          sorted[j] = idx[i] = k;
        }
        for (i = 0; i < n; i++) mrbbc_ary_push(&out, &ary_of(recv)->items[idx[i]]);
      } else {
        for (i = 0; i < len; i++) mrbbc_ary_push(&out, &ary_of(recv)->items[i]);
        for (i = 0; i < n; i++) {
          MV t;
          j = rand_upto(m, len - i) + i;
          t = ary_of(&out)->items[j];
          ary_of(&out)->items[j] = ary_of(&out)->items[i];
          ary_of(&out)->items[i] = t;
        }
        ary_of(&out)->len = n;
      }
      mv_store_counted(dst, out);
      gc_unprotect(mark);
      return;
    }
    default:
      mrbbc_raise("NotImplementedError", "this method is not lowered yet");
  }
}

