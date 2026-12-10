/* nfcpoly's C API (lib/poly/nfcpoly.h), from C: exit status 0 when every check passes. Run by tests/poly/run.sh
 * (POLY_PROGRAMS=capi), which compiles it with nfcc and links it with nfcxx together with the backends of TEST_AST /
 * TEST_LUA / TEST_RUBY / TEST_PYTHON / TEST_JS / TEST_PHP. The same checks run in each language through the snippets of
 * struct lang. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nfcpoly.h"

static int failures = 0, checks = 0;
static const char* g_lang = "";
#define CHECK(c)                                                    \
  do {                                                              \
    ++checks;                                                       \
    if (!(c)) {                                                     \
      printf("FAIL [%s] line %d: %s\n", g_lang, __LINE__, #c);      \
      if (nfcpoly_error_status() != NFCPOLY_OK)                     \
        printf("     last error: %s: %s\n", nfcpoly_error_class(), nfcpoly_error_message()); \
      ++failures;                                                   \
    }                                                               \
  } while (0)

/* ---- the snippets of one language --------------------------------------------------------------------------------- */
struct lang {
  const char* name;
  const char* add;          /* twice(20) + 2 -> 42 */
  const char* str;          /* shout("hi") -> "hi!" */
  const char* arr;          /* an array [1, 2, 3] */
  const char* func;         /* a function value taking (a, b) returning a * b */
  const char* ctor;         /* Counter.new(5), its add(2), then its value: 7 */
  const char* prop;         /* the property of the bound counter `ctr`, after setting it to 11: 11 */
  const char* rescue_host;  /* calls fail_fn() and returns the caught error's message */
  const char* raise_script; /* raises an error whose class is raise_class */
  const char* raise_class;
  const char* host_through; /* calls fail_fn() without rescuing */
  const char* bad_syntax;
  const char* var_read;     /* the bound variable `level` + 1 */
  const char* var_write;    /* sets `level` to 99 */
  const char* nested;       /* calls_back(f) where f is a script function raising raise_class; must surface as that */
};

static const struct lang kLangs[] = {
#ifdef TEST_AST
  {"ast", "return twice(20) + 2", "return shout('hi')", "return {1, 2, 3}", "return function(a, b) return a * b end",
   "local c = Counter.new(5) c:add(2) return c:value()", "ctr.count = 11 return ctr.count",
   "local ok, e = pcall(fail_fn) return e.message", "error('boom')", "LuaError", "return fail_fn()", "return 1 +",
   "return level + 1", "level = 99", "return calls_back(function() error('deep') end)"},
#endif
#if defined(TEST_LUA) || defined(TEST_AST) /* without TEST_LUA, "lua" is nfcast (poly.md, "Lua on nfcast") */
  {"lua", "return twice(20) + 2", "return shout('hi')", "return {1, 2, 3}", "return function(a, b) return a * b end",
   "local c = Counter.new(5) c:add(2) return c:value()", "ctr.count = 11 return ctr.count",
   "local ok, e = pcall(fail_fn) return e.message", "error('boom')", "LuaError", "return fail_fn()", "return 1 +",
   "return level + 1", "level = 99", "return calls_back(function() error('deep') end)"},
#endif
#ifdef TEST_RUBY
  {"ruby", "twice(20) + 2", "shout('hi')", "[1, 2, 3]", "lambda { |a, b| a * b }",
   "c = Counter.new(5); c.add(2); c.value", "ctr.count = 11; ctr.count",
   "begin; fail_fn; rescue => e; e.message; end", "raise ArgumentError, 'boom'", "ArgumentError", "fail_fn", "1 +",
   "level + 1", "self.level = 99", "calls_back(lambda { raise ArgumentError, 'deep' })"},
#endif
#ifdef TEST_PYTHON
  {"python", "twice(20) + 2", "shout('hi')", "[1, 2, 3]", "lambda a, b: a * b",
   "c = Counter(5); c.add(2); c.value()", "ctr.count = 11; ctr.count",
   "def _r():\n  try:\n    fail_fn()\n  except Exception as e:\n    return str(e)\n_r()", "raise ValueError('boom')",
   "ValueError", "fail_fn()", "1 +", "level + 1", "level = 99",
   "def _d():\n  raise ValueError('deep')\ncalls_back(_d)"},
#endif
#ifdef TEST_JS
  {"js", "twice(20) + 2", "shout('hi')", "[1, 2, 3]", "(a, b) => a * b",
   "const c = new Counter(5); c.add(2); c.value()", "ctr.count = 11; ctr.count",
   "(() => { try { fail_fn(); } catch (e) { return e.message; } })()", "throw new RangeError('boom')", "RangeError",
   "fail_fn()", "1 +", "level + 1", "level = 99", "calls_back(() => { throw new RangeError('deep'); })"},
#endif
#ifdef TEST_PHP
  {"php", "return twice(20) + 2;", "return shout('hi');", "return [1, 2, 3];",
   "return function ($a, $b) { return $a * $b; };",
   "$c = new Counter(5); $c->add(2); return $c->value();", "$GLOBALS['ctr']->count = 11; return $GLOBALS['ctr']->count;",
   "try { fail_fn(); } catch (Exception $e) { return $e->getMessage(); }", "throw new InvalidArgumentException('boom');",
   "InvalidArgumentException", "return fail_fn();", "return 1 +;", "return level() + 1;", "level(99);",
   "return calls_back(function () { throw new InvalidArgumentException('deep'); });"},
#endif
};

/* ---- the host side ------------------------------------------------------------------------------------------------ */
static nfcpoly_status twice(void* ud, const nfcpoly_value* const* args, size_t n, nfcpoly_value** out) {
  int64_t x;
  nfcpoly_status st;
  (void)ud;
  (void)n;
  if ((st = nfcpoly_value_as_int(args[0], &x)) != NFCPOLY_OK) return st; /* a TypeError in the script */
  *out = nfcpoly_value_int(2 * x);
  return NFCPOLY_OK;
}

static nfcpoly_status shout(void* ud, const nfcpoly_value* const* args, size_t n, nfcpoly_value** out) {
  const char* p;
  size_t len;
  char buf[64];
  nfcpoly_status st;
  (void)ud;
  (void)n;
  if ((st = nfcpoly_value_as_string((nfcpoly_value*)args[0], &p, &len)) != NFCPOLY_OK) return st;
  if (len > 60) return nfcpoly_raise("ArgumentError", "too long");
  memcpy(buf, p, len);
  buf[len] = '!';
  *out = nfcpoly_value_string(buf, (ptrdiff_t)len + 1);
  return NFCPOLY_OK;
}

static nfcpoly_status fail_fn(void* ud, const nfcpoly_value* const* args, size_t n, nfcpoly_value** out) {
  (void)ud;
  (void)args;
  (void)n;
  (void)out;
  return nfcpoly_raise("DiskError", "disk on fire");
}

/* calls its argument; a script error passes back into the script as itself */
static nfcpoly_status calls_back(void* ud, const nfcpoly_value* const* args, size_t n, nfcpoly_value** out) {
  (void)ud;
  (void)n;
  return nfcpoly_value_execute(args[0], NULL, 0, out);
}

static int freed_userdata = 0;
static void free_ud(void* p) { freed_userdata += *(int*)p; }

static int64_t level = 7;
static nfcpoly_status level_get(void* ud, nfcpoly_value** out) {
  (void)ud;
  *out = nfcpoly_value_int(level);
  return NFCPOLY_OK;
}
static nfcpoly_status level_set(void* ud, const nfcpoly_value* v) {
  (void)ud;
  return nfcpoly_value_as_int(v, &level);
}
/* PHP has no bound variables of this kind: level() reads it, level(x) writes it */
static nfcpoly_status level_fn(void* ud, const nfcpoly_value* const* args, size_t n, nfcpoly_value** out) {
  (void)n;
  if (nfcpoly_value_kind(args[0]) == NFCPOLY_NIL) return level_get(ud, out);
  return level_set(ud, args[0]);
}

struct counter {
  int64_t count;
};
static int live_counters = 0;
static void counter_destroy(void* p) {
  --live_counters;
  free(p);
}
static nfcpoly_status counter_new(void* ud, const nfcpoly_value* const* args, size_t n, void** obj) {
  struct counter* c;
  int64_t start = 0;
  nfcpoly_status st;
  (void)ud;
  (void)n;
  if (nfcpoly_value_kind(args[0]) != NFCPOLY_NIL && (st = nfcpoly_value_as_int(args[0], &start)) != NFCPOLY_OK) return st;
  c = (struct counter*)malloc(sizeof *c);
  c->count = start;
  ++live_counters;
  *obj = c;
  return NFCPOLY_OK;
}
static nfcpoly_status counter_add(void* ud, void* self, const nfcpoly_value* const* args, size_t n, nfcpoly_value** out) {
  int64_t k;
  nfcpoly_status st;
  (void)ud;
  (void)n;
  (void)out;
  if ((st = nfcpoly_value_as_int(args[0], &k)) != NFCPOLY_OK) return st;
  ((struct counter*)self)->count += k;
  return NFCPOLY_OK;
}
static nfcpoly_status counter_value(void* ud, void* self, const nfcpoly_value* const* args, size_t n, nfcpoly_value** out) {
  (void)ud;
  (void)args;
  (void)n;
  *out = nfcpoly_value_int(((struct counter*)self)->count);
  return NFCPOLY_OK;
}
static nfcpoly_status counter_set(void* ud, void* self, const nfcpoly_value* const* args, size_t n, nfcpoly_value** out) {
  (void)ud;
  (void)n;
  (void)out;
  return nfcpoly_value_as_int(args[0], &((struct counter*)self)->count);
}

static int is_lang(const char* a, const char* b) { return strcmp(a, b) == 0; }

static int64_t eval_int(nfcpoly_context* ctx, const char* lang, const char* code, int64_t fallback) {
  nfcpoly_value* v = NULL;
  int64_t x = fallback;
  if (nfcpoly_eval(ctx, lang, code, -1, &v) != NFCPOLY_OK) return fallback;
  if (nfcpoly_value_as_int(v, &x) != NFCPOLY_OK) x = fallback;
  nfcpoly_value_free(v);
  return x;
}

static int eval_str_eq(nfcpoly_context* ctx, const char* lang, const char* code, const char* want) {
  nfcpoly_value* v = NULL;
  const char* p;
  size_t len;
  int ok;
  if (nfcpoly_eval(ctx, lang, code, -1, &v) != NFCPOLY_OK) return 0;
  ok = nfcpoly_value_as_string(v, &p, &len) == NFCPOLY_OK && len == strlen(want) && memcmp(p, want, len) == 0;
  if (!ok && nfcpoly_value_kind(v) != NFCPOLY_NIL) printf("     got %s\n", nfcpoly_value_inspect(v));
  nfcpoly_value_free(v);
  return ok;
}

static void lang_tests(const struct lang* L) {
  nfcpoly_context* ctx = nfcpoly_context_new();
  nfcpoly_class* counter = NULL;
  nfcpoly_value *v = NULL, *f = NULL, *e = NULL, *args[2], *ctr;
  struct counter shared = {3};
  static int ud_twice = 1, ud_level = 10;
  const char* p;
  size_t len, k;
  int64_t x;
  double d;
  int b, php = is_lang(L->name, "php");

  g_lang = L->name;
  freed_userdata = 0;
  live_counters = 0;
  CHECK(ctx != NULL);
  CHECK(nfcpoly_bind_fn(ctx, "twice", 1, 1, twice, &ud_twice, free_ud) == NFCPOLY_OK);
  CHECK(nfcpoly_bind_fn(ctx, "shout", 1, 1, shout, NULL, NULL) == NFCPOLY_OK);
  CHECK(nfcpoly_bind_fn(ctx, "fail_fn", 0, 0, fail_fn, NULL, NULL) == NFCPOLY_OK);
  CHECK(nfcpoly_bind_fn(ctx, "calls_back", 1, 1, calls_back, NULL, NULL) == NFCPOLY_OK);
  if (php) CHECK(nfcpoly_bind_fn(ctx, "level", 0, 1, level_fn, NULL, NULL) == NFCPOLY_OK);
  else CHECK(nfcpoly_bind_variable(ctx, "level", level_get, level_set, &ud_level, free_ud) == NFCPOLY_OK);
  CHECK(nfcpoly_def_class(ctx, "Counter", counter_destroy, &counter) == NFCPOLY_OK);
  CHECK(nfcpoly_class_ctor(counter, 0, 1, counter_new, NULL) == NFCPOLY_OK);
  CHECK(nfcpoly_class_method(counter, "add", 1, 1, counter_add, NULL) == NFCPOLY_OK);
  CHECK(nfcpoly_class_method(counter, "value", 0, 0, counter_value, NULL) == NFCPOLY_OK);
  CHECK(nfcpoly_class_property(counter, "count", counter_value, counter_set, NULL) == NFCPOLY_OK);
  ctr = nfcpoly_value_object(counter, &shared, 0);
  CHECK(nfcpoly_set(ctx, "ctr", ctr) == NFCPOLY_OK);
  nfcpoly_value_free(ctr);

  /* the API's own argument checks */
  CHECK(nfcpoly_bind_fn(ctx, "Bad", 0, 0, fail_fn, NULL, NULL) == NFCPOLY_ERR_OTHER);
  CHECK(nfcpoly_bind_fn(ctx, "bad", 2, 1, fail_fn, NULL, NULL) == NFCPOLY_ERR_ARGUMENT);
  CHECK(nfcpoly_eval(ctx, "cobol", "x", -1, NULL) == NFCPOLY_ERR_UNSUPPORTED);

  /* functions, strings, arrays */
  CHECK(eval_int(ctx, L->name, L->add, -1) == 42);
  CHECK(eval_str_eq(ctx, L->name, L->str, "hi!"));
  CHECK(nfcpoly_eval(ctx, L->name, L->arr, -1, &v) == NFCPOLY_OK);
  CHECK(nfcpoly_value_kind(v) == NFCPOLY_ARRAY);
  CHECK(nfcpoly_value_array_len(v, &len) == NFCPOLY_OK && len == 3);
  for (k = 0; k < 3; ++k) {
    CHECK(nfcpoly_value_array_get(v, k, &e) == NFCPOLY_OK);
    CHECK(nfcpoly_value_as_int(e, &x) == NFCPOLY_OK && x == (int64_t)k + 1);
    nfcpoly_value_free(e);
    e = NULL;
  }
  CHECK(nfcpoly_value_array_get(v, 3, &e) == NFCPOLY_ERR_ARGUMENT);
  CHECK(nfcpoly_value_as_int(v, &x) == NFCPOLY_ERR_CONVERSION);
  CHECK(strcmp(nfcpoly_error_class(), "ConversionError") == 0);
  nfcpoly_value_free(v);
  v = NULL;

  /* a script function called from C, with C values, and an array passed in */
  CHECK(nfcpoly_eval(ctx, L->name, L->func, -1, &f) == NFCPOLY_OK);
  args[0] = nfcpoly_value_int(6);
  args[1] = nfcpoly_value_float(7.0);
  CHECK(nfcpoly_value_execute(f, (const nfcpoly_value* const*)args, 2, &v) == NFCPOLY_OK);
  CHECK(nfcpoly_value_as_float(v, &d) == NFCPOLY_OK && d == 42.0);
  nfcpoly_value_free(v);
  v = NULL;
  nfcpoly_value_free(args[0]);
  nfcpoly_value_free(args[1]);
  nfcpoly_value_free(f);

  /* classes: a constructor, methods, a property of a C object the host owns */
  CHECK(eval_int(ctx, L->name, L->ctor, -1) == 7);
  CHECK(eval_int(ctx, L->name, L->prop, -1) == 11);
  CHECK(shared.count == 11);
  v = nfcpoly_value_object(counter, &shared, 0);
  CHECK(nfcpoly_value_kind(v) == NFCPOLY_OBJECT);
  {
    void* obj = NULL;
    CHECK(nfcpoly_value_as_object(v, counter, 0, &obj) == NFCPOLY_OK && obj == &shared);
  }
  nfcpoly_value_free(v);
  v = NULL;

  /* errors: a host error rescued in the script, a script error, a host error nothing rescued, a syntax error */
  CHECK(eval_str_eq(ctx, L->name, L->rescue_host, "disk on fire"));
  CHECK(nfcpoly_eval(ctx, L->name, L->raise_script, -1, NULL) == NFCPOLY_ERR_SCRIPT);
  CHECK(strcmp(nfcpoly_error_class(), L->raise_class) == 0);
  CHECK(strstr(nfcpoly_error_message(), "boom") != NULL);
  CHECK(nfcpoly_eval(ctx, L->name, L->host_through, -1, NULL) == NFCPOLY_ERR_HOST);
  CHECK(strcmp(nfcpoly_error_class(), "DiskError") == 0 && strcmp(nfcpoly_error_message(), "disk on fire") == 0);
  CHECK(nfcpoly_eval(ctx, L->name, L->bad_syntax, -1, NULL) == NFCPOLY_ERR_SYNTAX);
  /* a bad argument to a bound function is a script error the host sees */
  CHECK(nfcpoly_eval(ctx, L->name, php ? "return twice('x');" : "twice('x')", -1, NULL) != NFCPOLY_OK);
  /* a script error from a nested call into the script passes through the C callback as itself */
  CHECK(nfcpoly_eval(ctx, L->name, L->nested, -1, NULL) == NFCPOLY_ERR_SCRIPT);
  CHECK(strcmp(nfcpoly_error_class(), L->raise_class) == 0 && strstr(nfcpoly_error_message(), "deep") != NULL);

  /* a variable read and written through C */
  level = 7;
  CHECK(eval_int(ctx, L->name, L->var_read, -1) == 8);
  CHECK(nfcpoly_eval(ctx, L->name, L->var_write, -1, NULL) == NFCPOLY_OK);
  CHECK(level == 99);

  /* plain values made in C and set as globals */
  v = nfcpoly_value_bool(1);
  CHECK(nfcpoly_value_as_bool(v, &b) == NFCPOLY_OK && b == 1);
  CHECK(nfcpoly_value_as_int(v, &x) == NFCPOLY_ERR_CONVERSION);
  nfcpoly_value_free(v);
  v = nfcpoly_value_string("a\0b", 3);
  CHECK(nfcpoly_value_as_string(v, &p, &len) == NFCPOLY_OK && len == 3 && p[1] == 0);
  nfcpoly_value_free(v);
  v = NULL;

  nfcpoly_context_free(ctx);
  CHECK(live_counters == 0);
  CHECK(freed_userdata == (php ? 1 : 11));
}

int main(void) {
  size_t k;
  const char* name;
  printf("-- languages:");
  for (k = 0; (name = nfcpoly_language(k)) != NULL; ++k) printf(" %s", name);
  printf("\n");
  for (k = 0; k < sizeof kLangs / sizeof kLangs[0]; ++k) lang_tests(&kLangs[k]);
  /* a value outlives its context as plain data */
  {
    nfcpoly_context* ctx = nfcpoly_context_new();
    nfcpoly_value* v = NULL;
    int64_t x = 0;
    g_lang = "lifetime";
    if (sizeof kLangs / sizeof kLangs[0] > 0) {
      CHECK(nfcpoly_eval(ctx, kLangs[0].name, is_lang(kLangs[0].name, "php") ? "return 5;" : (is_lang(kLangs[0].name, "ast") || is_lang(kLangs[0].name, "lua")) ? "return 5" : "5", -1, &v) == NFCPOLY_OK);
    }
    nfcpoly_context_free(ctx);
    if (v) CHECK(nfcpoly_value_as_int(v, &x) == NFCPOLY_OK && x == 5);
    nfcpoly_value_free(v);
  }
  printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
