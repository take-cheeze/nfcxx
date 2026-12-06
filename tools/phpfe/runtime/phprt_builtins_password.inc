/* ext/standard's password API and crypt(): bcrypt ($2y$) and the other crypt(3) schemes through libxcrypt's crypt_r,
 * argon2i and argon2id through libargon2, with php's defaults (bcrypt cost 10; argon2 64 MiB, 4 passes, 1 thread),
 * option checks and messages. Included by phprt_builtins_ext.inc. */
#include <argon2.h>
#include <crypt.h>
#include <sys/random.h>

enum { PW_UNKNOWN, PW_BCRYPT, PW_ARGON2I, PW_ARGON2ID };

static void pw_random(unsigned char *b, size_t n) {
  for (size_t got = 0; got < n;) {
    ssize_t k = getrandom(b + got, n - got, 0);
    if (k <= 0) break;
    got += (size_t)k;
  }
}

/* password_hash's $algo: a name, null (the default), or one of the old integers */
static int pw_algo(const PV *a, const char *fn) {
  if (a->tag == PHP_NULL) return PW_BCRYPT;
  if (a->tag == PHP_LONG) {
    if (a->v >= 1 && a->v <= 3) return (int)a->v;
  } else {
    const char *s = to_str(a)->s;
    if (!strcmp(s, "2y")) return PW_BCRYPT;
    if (!strcmp(s, "argon2i")) return PW_ARGON2I;
    if (!strcmp(s, "argon2id")) return PW_ARGON2ID;
  }
  char m[160];
  snprintf(m, sizeof m, "%s(): Argument #2 ($algo) must be a valid password hashing algorithm", fn);
  phprt_throw_new("ValueError", m);
  return PW_UNKNOWN;
}

/* an option of the $options array, or DEF */
static int64_t pw_opt(const PV *opts, const char *name, int64_t def) {
  if (!opts || opts->tag != PHP_ARRAY) return def;
  int64_t e = arr_find_cstr(arr(opts), name);
  return e < 0 ? def : get_long(deref(&arr(opts)->vals[e]));
}

typedef struct {
  int algo;
  int64_t cost, m, t, p;
} PwInfo;

/* what a hash says of itself (password_get_info) */
static PwInfo pw_info(PStr *h) {
  PwInfo i = {PW_UNKNOWN, 0, 0, 0, 0};
  if (h->len == 60 && !strncmp(h->s, "$2y$", 4) && isdigit((unsigned char)h->s[4]) &&
      isdigit((unsigned char)h->s[5]) && h->s[6] == '$') {
    i.algo = PW_BCRYPT;
    i.cost = (h->s[4] - '0') * 10 + (h->s[5] - '0');
  } else if (!strncmp(h->s, "$argon2i$", 9) || !strncmp(h->s, "$argon2id$", 10)) {
    int id = h->s[8] == 'd';
    long long v = 0, m = 0, t = 0, p = 0;
    if (sscanf(h->s + (id ? 10 : 9), "v=%lld$m=%lld,t=%lld,p=%lld", &v, &m, &t, &p) == 4) {
      i.algo = id ? PW_ARGON2ID : PW_ARGON2I;
      i.m = m;
      i.t = t;
      i.p = p;
    }
  }
  return i;
}

static PStr *pw_bcrypt(PStr *pw, int64_t cost) {
  if (memchr(pw->s, 0, (size_t)pw->len)) phprt_throw_new("ValueError", "Bcrypt password must not contain null character");
  if (cost < 4 || cost > 31) {
    char m[96];
    snprintf(m, sizeof m, "Invalid bcrypt cost parameter specified: %lld", (long long)cost);
    phprt_throw_new("ValueError", m);
  }
  unsigned char rnd[16];
  pw_random(rnd, sizeof rnd);
  char setting[CRYPT_GENSALT_OUTPUT_SIZE];
  if (!crypt_gensalt_rn("$2y$", (unsigned long)cost, (const char *)rnd, sizeof rnd, setting, sizeof setting))
    return NULL;
  struct crypt_data d;
  memset(&d, 0, sizeof d);
  const char *h = crypt_rn(pw->s, setting, &d, sizeof d);
  return h && h[0] != '*' ? cstr(h) : NULL;
}

static PStr *pw_argon2(PStr *pw, int algo, int64_t m, int64_t t, int64_t p) {
  if (m < ARGON2_MIN_MEMORY || m > ARGON2_MAX_MEMORY)
    phprt_throw_new("ValueError", "Memory cost is outside of allowed memory range");
  if (t < ARGON2_MIN_TIME || t > ARGON2_MAX_TIME) phprt_throw_new("ValueError", "Time cost is outside of allowed time range");
  if (p < ARGON2_MIN_THREADS || p > ARGON2_MAX_THREADS) phprt_throw_new("ValueError", "Invalid number of threads");
  argon2_type type = algo == PW_ARGON2ID ? Argon2_id : Argon2_i;
  unsigned char salt[16];
  pw_random(salt, sizeof salt);
  size_t n = argon2_encodedlen((uint32_t)t, (uint32_t)m, (uint32_t)p, sizeof salt, 32, type);
  char *enc = xalloc(n + 1);
  int rc = argon2_hash((uint32_t)t, (uint32_t)m, (uint32_t)p, pw->s, (size_t)pw->len, salt, sizeof salt, NULL, 32,
                       enc, n, type, ARGON2_VERSION_NUMBER);
  PStr *s = rc == ARGON2_OK ? cstr(enc) : NULL;
  free(enc);
  return s;
}

static int password_builtin(int id, PV *r, PV *args, int nargs) {
  switch (id) {
    case B_PASSWORD_HASH: {
      PStr *pw = to_str(deref(&args[0]));
      int algo = pw_algo(deref(&args[1]), "password_hash");
      const PV *opts = nargs > 2 ? deref(&args[2]) : NULL;
      if (opts && opts->tag == PHP_ARRAY && arr_find_cstr(arr(opts), "salt") >= 0)
        warnf("password_hash(): The \"salt\" option has been ignored, since providing a custom salt is no longer "
              "supported");
      PStr *h = algo == PW_BCRYPT ? pw_bcrypt(pw, pw_opt(opts, "cost", 10))
                                  : pw_argon2(pw, algo, pw_opt(opts, "memory_cost", 65536),
                                              pw_opt(opts, "time_cost", 4), pw_opt(opts, "threads", 1));
      if (!h) phprt_throw_new("Error", "Password hashing failed for unknown reason");
      set_pstr(r, h);
      return 1;
    }
    case B_PASSWORD_VERIFY: {
      PStr *pw = to_str(deref(&args[0])), *hash = to_str(deref(&args[1]));
      if (!strncmp(hash->s, "$argon2id$", 10) || !strncmp(hash->s, "$argon2i$", 9)) {
        argon2_type type = hash->s[8] == 'd' ? Argon2_id : Argon2_i;
        set_bool(r, argon2_verify(hash->s, pw->s, (size_t)pw->len, type) == ARGON2_OK);
        return 1;
      }
      struct crypt_data d;
      memset(&d, 0, sizeof d);
      const char *h = crypt_rn(pw->s, hash->s, &d, sizeof d);
      int ok = h && h[0] != '*' && (int64_t)strlen(h) == hash->len;
      unsigned char acc = 0;
      for (int64_t i = 0; ok && i < hash->len; i++) acc |= (unsigned char)(h[i] ^ hash->s[i]);
      set_bool(r, ok && !acc);
      return 1;
    }
    case B_PASSWORD_GET_INFO: {
      PwInfo i = pw_info(to_str(deref(&args[0])));
      static const char *const names[] = {NULL, "2y", "argon2i", "argon2id"};
      PArr *a = new_arr(4), *o = new_arr(4);
      if (i.algo == PW_UNKNOWN) set_null(arr_set_cstr(a, "algo"));
      else set_pstr(arr_set_cstr(a, "algo"), cstr(names[i.algo]));
      set_pstr(arr_set_cstr(a, "algoName"), cstr(i.algo == PW_UNKNOWN ? "unknown"
                                                 : i.algo == PW_BCRYPT ? "bcrypt"
                                                                       : names[i.algo]));
      if (i.algo == PW_BCRYPT) set_long(arr_set_cstr(o, "cost"), i.cost);
      else if (i.algo != PW_UNKNOWN) {
        set_long(arr_set_cstr(o, "memory_cost"), i.m);
        set_long(arr_set_cstr(o, "time_cost"), i.t);
        set_long(arr_set_cstr(o, "threads"), i.p);
      }
      set_parr(arr_set_cstr(a, "options"), o);
      set_parr(r, a);
      return 1;
    }
    case B_PASSWORD_NEEDS_REHASH: {
      PwInfo i = pw_info(to_str(deref(&args[0])));
      int algo = pw_algo(deref(&args[1]), "password_needs_rehash");
      const PV *opts = nargs > 2 ? deref(&args[2]) : NULL;
      int need = i.algo != algo;
      if (!need && algo == PW_BCRYPT) need = i.cost != pw_opt(opts, "cost", 10);
      else if (!need)
        need = i.m != pw_opt(opts, "memory_cost", 65536) || i.t != pw_opt(opts, "time_cost", 4) ||
               i.p != pw_opt(opts, "threads", 1);
      set_bool(r, need);
      return 1;
    }
    case B_PASSWORD_ALGOS: {
      PArr *a = new_arr(4);
      set_pstr(arr_append(a), cstr("2y"));
      set_pstr(arr_append(a), cstr("argon2i"));
      set_pstr(arr_append(a), cstr("argon2id"));
      set_parr(r, a);
      return 1;
    }
    case B_CRYPT: {
      PStr *s = to_str(deref(&args[0])), *salt = to_str(deref(&args[1]));
      struct crypt_data d;
      memset(&d, 0, sizeof d);
      const char *h = crypt_rn(s->s, salt->s, &d, sizeof d);
      /* a failure is "*0", or "*1" when the salt itself starts "*0" (php's rule) */
      if (!h || h[0] == '*') set_pstr(r, cstr(salt->s[0] == '*' && salt->s[1] == '0' ? "*1" : "*0"));
      else set_pstr(r, cstr(h));
      return 1;
    }
  }
  return 0;
}
