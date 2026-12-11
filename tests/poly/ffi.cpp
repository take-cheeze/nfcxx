// nfcpoly: the ffi module (Context::enable_ffi, lib/ffi/nfcffi_cdef.hpp): C prototypes declared at run time and called directly,
// from every language, on functions of the C library and of libm. Built by tests/poly/run.sh next to host.cpp with the same
// TEST_* macros; exit status 0 when every check passes.
#include <cstdio>
#include <string>

#include "nfcpoly.hpp"

using nfcpoly::Context;
using nfcpoly::Value;

static int failures = 0, checks = 0;
static const char* g_lang = "";
#define CHECK(...)                                                                \
  do {                                                                            \
    ++checks;                                                                     \
    if (!(__VA_ARGS__)) {                                                         \
      std::printf("FAIL [%s] line %d: %s\n", g_lang, __LINE__, #__VA_ARGS__);     \
      ++failures;                                                                 \
    }                                                                             \
  } while (0)

static const char* kDecls =
    "size_t strlen(const char *s);\n"
    "int abs(int); long labs(long);\n"
    "double ldexp(double x, int exp);\n"
    "int snprintf(char *buf, size_t n, const char *fmt, ...);\n"
    "void *memset(void *s, int c, size_t n);\n"
    "char *getenv(const char *name);\n"
    "int toupper(int c);\n"
    "double strtod(const char *s, char **end);\n"
    "unsigned long long strtoull(const char *s, char **end, int base);\n"
    "int strcmp(const char *, const char *);\n"
    "char *strchr(const char *s, int c);\n"
    "typedef struct _IO_FILE FILE;\n"
    "double fabs(double); float sqrtf(float); float fmaf(float a, float b, float c);\n"
    "void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));\n";

struct Lg {
  const char* id;
  const char* open;   // an array literal
  const char* close;
  const char* let;    // defines a global: %1 = %2
  bool go;            // capitalized names
  bool colon;         // Lua: obj:method()
  bool objects;       // FfiBuffer and FfiLibrary objects (not astro)
  const char* cmp;    // a comparator of two byte addresses (returns -1, 0, 1), for qsort; nullptr: no callbacks here
  const char* boom;   // a comparator that raises a script error
};

static std::string fmt(const char* f, const std::string& a, const std::string& b) {
  std::string out;
  for (const char* p = f; *p; ++p) {
    if (p[0] == '%' && p[1] == '1') out += a, ++p;
    else if (p[0] == '%' && p[1] == '2') out += b, ++p;
    else out += *p;
  }
  return out;
}

template <class F>
static bool throws(F f, const char* what) {
  try {
    f();
  } catch (const std::exception& e) {
    if (what && std::string(e.what()).find(what) == std::string::npos) {
      std::printf("  (message was: %s)\n", e.what());
      return false;
    }
    return true;
  }
  return false;
}

static void run_lang(const Lg& lg) {
  g_lang = lg.id;
  Context ctx;
  ctx.enable_ffi();
  const char* id = lg.id;
  auto m = [&](std::string n) {
    if (lg.go) n[0] = static_cast<char>(n[0] - 'a' + 'A');
    return n;
  };
  auto arr = [&](const std::string& items) { return std::string(lg.open) + items + lg.close; };
  auto call = [&](const std::string& fn, const std::string& args) { return "ffi." + m("call") + "(\"" + fn + "\", " + arr(args) + ")"; };
  auto meth = [&](const std::string& obj, const std::string& f, const std::string& args) {
    return obj + (lg.colon ? ":" : ".") + m(f) + "(" + args + ")";
  };
  ctx.eval_void(id, "ffi." + m("cdef") + "(\"" + std::string("size_t strlen(const char *s); int abs(int);") + "\")");
  ctx.set("decls", std::string(kDecls));
  ctx.eval_void(id, "ffi." + m("cdef") + "(decls)");
  CHECK(ctx.eval<long long>(id, call("strlen", "\"hello\"")) == 5);
  CHECK(ctx.eval<int>(id, call("abs", "-7")) == 7);
  CHECK(ctx.eval<long long>(id, call("labs", "-12345678901")) == 12345678901LL);
  CHECK(ctx.eval<double>(id, call("ldexp", "0.75, 4")) == 12.0);
  CHECK(ctx.eval<double>(id, call("ldexp", "3, 1")) == 6.0);  // an integer for a double parameter
  CHECK(ctx.eval<int>(id, call("toupper", "97")) == 'A');
  std::string nil = "0";  // NULL: the integer 0 (a Lua table would drop a trailing nil)
  CHECK(ctx.eval<double>(id, call("strtod", "\"2.5e3xyz\", " + nil)) == 2500.0);
  CHECK(ctx.eval<int>(id, call("strcmp", "\"abc\", \"abd\"")) < 0);
  CHECK(ctx.eval<long long>(id, call("strtoull", "\"18446744073709551615\", " + nil + ", 10")) == -1);  // wraps, as in Lua
  CHECK(ctx.eval<std::string>(id, call("strchr", "\"key=value\", 61")) == "=value");  // char * results are strings
  CHECK(ctx.eval<bool>(id, "ffi." + m("has") + "(\"strlen\")"));
  CHECK(!ctx.eval<bool>(id, "ffi." + m("has") + "(\"no_such_function_here\")"));
  CHECK(throws([&] { ctx.eval_void(id, call("undeclared_fn", "")); }, "is not declared"));
  CHECK(throws([&] { ctx.eval_void(id, call("strlen", "")); }, "takes 1 arguments, got 0"));
  CHECK(throws([&] { ctx.eval_void(id, call("abs", "\"x\"")); }, "argument 1 of abs: expected a number"));
  CHECK(throws([&] { ctx.eval_void(id, "ffi." + m("cdef") + "(\"struct s { int a; };\")"); }, "struct definitions are not supported"));
  if (!lg.objects) return;
  // a buffer C writes into, and a variadic call
  ctx.eval_void(id, fmt(lg.let, "buf", "ffi." + m("buffer") + "(32)"));
  CHECK(ctx.eval<long long>(id, meth("buf", "size", "")) == 32);
  CHECK(ctx.eval<int>(id, call("snprintf", "buf, 32, \"%d-%s-%.2f\", 42, \"x\", 2.5")) == 9);
  CHECK(ctx.eval<std::string>(id, meth("buf", "string", "")) == "42-x-2.50");
  CHECK(ctx.eval<std::string>(id, "ffi." + m("string") + "(buf)") == "42-x-2.50");
  CHECK(ctx.eval<std::string>(id, "ffi." + m("string") + "(" + meth("buf", "address", "") + ", 2)") == "42");
  ctx.eval_void(id, call("memset", "buf, 65, 3"));
  CHECK(ctx.eval<std::string>(id, meth("buf", "string", "")) == "AAAx-2.50");
  CHECK(ctx.eval<int>(id, meth("buf", "get", "1")) == 'A');
  ctx.eval_void(id, meth("buf", "set", "3, 0"));
  CHECK(ctx.eval<std::string>(id, meth("buf", "string", "")) == "AAA");
  CHECK(ctx.eval<std::string>(id, meth("buf", "string", "5")) == std::string("AAA\0-", 5));
  // a library by its short name: libm
  ctx.eval_void(id, fmt(lg.let, "libm", "ffi." + m("load") + "(\"m\")"));
  CHECK(ctx.eval<double>(id, meth("libm", "call", "\"fabs\", " + arr("-2.5"))) == 2.5);
  CHECK(ctx.eval<double>(id, meth("libm", "call", "\"sqrtf\", " + arr("2.25"))) == 1.5);  // float argument and result
  CHECK(ctx.eval<double>(id, meth("libm", "call", "\"fmaf\", " + arr("2, 3, 0.5"))) == 6.5);
  CHECK(throws([&] { ctx.eval_void(id, "ffi." + m("load") + "(\"no_such_library_nfcffi\")"); }, "cannot load"));
  if (!lg.cmp) return;
  // qsort with a script comparator: the C side calls the script for each comparison (a compiled wrapper, nfcffi).
  const std::string cmp = lg.cmp, boom = lg.boom;
  auto fresh = [&] { ctx.eval_void(id, fmt(lg.let, "cbuf", "ffi." + m("buffer") + "(\"dcba\")")); };
  fresh();
  ctx.eval_void(id, call("qsort", "cbuf, 4, 1, " + cmp));
  CHECK(ctx.eval<std::string>(id, meth("cbuf", "string", "")) == "abcd");
  // An error of the comparator reaches the host as an error of the call, and the context works after it.
  fresh();
  CHECK(throws([&] { ctx.eval_void(id, call("qsort", "cbuf, 4, 1, " + boom)); }, nullptr));
  fresh();
  ctx.eval_void(id, call("qsort", "cbuf, 4, 1, " + cmp));
  CHECK(ctx.eval<std::string>(id, meth("cbuf", "string", "")) == "abcd");
}

static void run(const Lg& lg) {
  try {
    run_lang(lg);
  } catch (const std::exception& e) {
    std::printf("FAIL [%s] exception: %s\n", lg.id, e.what());
    ++failures;
  }
}

#ifdef TEST_PHP
// PHP: statements over $variables (`return` gives the value), so its checks are written here, not through Lg.
static void php_checks() {
  g_lang = "php";
  Context ctx;
  ctx.enable_ffi();
  ctx.eval_void("php", "$ffi->cdef('size_t strlen(const char *s); int abs(int); double ldexp(double, int); int snprintf(char *, size_t, const char *, ...);');");
  CHECK(ctx.eval<long long>("php", "return $ffi->call('strlen', ['hello']);") == 5);
  CHECK(ctx.eval<int>("php", "return $ffi->call('abs', [-7]);") == 7);
  CHECK(ctx.eval<double>("php", "return $ffi->call('ldexp', [1.5, 3]);") == 12.0);
  CHECK(ctx.eval<std::string>("php", "$b = $ffi->buffer(16); $ffi->call('snprintf', [$b, 16, '%d-%s', 42, 'x']); return $b->string();") == "42-x");
  CHECK(ctx.eval<double>("php", "$m = $ffi->load('m'); $ffi->cdef('double fabs(double);'); return $m->call('fabs', [-2.5]);") == 2.5);
  CHECK(throws([&] { ctx.eval_void("php", "$ffi->call('nope', []);"); }, "nope"));
}
#endif

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef TEST_RUBY
  run({"ruby", "[", "]", "%1 = %2", false, false, true,
       "->(a, b) { x = ffi.string(a, 1); y = ffi.string(b, 1); x < y ? -1 : (x > y ? 1 : 0) }", "->(a, b) { raise 'boom' }"});
#endif
#ifdef TEST_LUA
  run({"lua", "{", "}", "%1 = %2", false, true, true,
       "function(a, b) local x, y = ffi.string(a, 1), ffi.string(b, 1) if x < y then return -1 elseif x > y then return 1 else return 0 end end",
       "function(a, b) error('boom') end"});
#endif
#ifdef TEST_AST
  run({"ast", "{", "}", "%1 = %2", false, true, true, nullptr, nullptr});
#endif
#ifdef TEST_PYTHON
  run({"python", "[", "]", "%1 = %2", false, false, true,
       "lambda a, b: -1 if ffi.string(a, 1) < ffi.string(b, 1) else (1 if ffi.string(a, 1) > ffi.string(b, 1) else 0)",
       "lambda a, b: 1 // 0"});
#endif
#ifdef TEST_JS
  run({"js", "[", "]", "var %1 = %2", false, false, true,
       "(a, b) => { const x = ffi.string(a, 1), y = ffi.string(b, 1); return x < y ? -1 : (x > y ? 1 : 0); }",
       "(a, b) => { throw new Error('boom'); }"});
#endif
#ifdef TEST_GO
  run({"go", "[]any{", "}", "%1 := %2", true, false, true, nullptr, nullptr});
#endif
#ifdef TEST_ASTRO
  run({"astro", "{", "}", "%1 = %2", false, true, false, nullptr, nullptr});
#endif
#ifdef TEST_PHP
  try {
    php_checks();
  } catch (const std::exception& e) {
    std::printf("FAIL [php] exception: %s\n", e.what());
    ++failures;
  }
#endif
  if (failures) {
    std::printf("%d of %d checks failed\n", failures, checks);
    return 1;
  }
  std::printf("all %d checks passed\n", checks);
  return 0;
}
