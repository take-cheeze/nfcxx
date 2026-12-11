// nfcpoly: system calls, native library calls and native memory (lib/poly/nfcpoly_sys.cpp, nfcpoly::bind_sys) from every
// language. Built by tests/poly/run.sh next to host.cpp with the same TEST_* macros; exit status 0 when every check passes.
// On Linux it checks syscall / syscall_nr against the kernel; elsewhere (Windows, built by tests/poly/win32.sh) the Win32 checks.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstddef>
#endif

#include "nfcpoly.hpp"
#include "nfcpoly_sys.hpp"

using nfcpoly::Context;
using nfcpoly::Value;

static int failures = 0, checks = 0;
static const char* g_lang = "";
static std::string g_code;  // the last snippet, printed when an exception nothing expected ends the test
#define CHECK(c)                                                                  \
  do {                                                                            \
    ++checks;                                                                     \
    if (!(c)) {                                                                   \
      std::printf("FAIL [%s] line %d: %s\n", g_lang, __LINE__, #c);               \
      ++failures;                                                                 \
    }                                                                             \
  } while (0)

// How a language spells the few things the checks need. Every check is otherwise plain function calls with double-quoted
// strings, which all of them share. PHP (lib/poly/nfcpoly_php.cpp) is a statement language: an expression is evaluated as
// `return EXPR;` (code), its variables are $NAME (var_prefix), methods are ->, and prog's program starts with the open tag
// so that code leaves it as it is.
struct Lg {
  const char* id;
  enum Style { Ruby, Lua, Python, Js, Go, Php } style;
  bool classes = true;  // false for astro: no Mem

  std::string nil() const {
    switch (style) {
      case Python: return "None";
      case Js: case Php: return "null";
      default: return "nil";
    }
  }
  std::string as_int(const std::string& e) const { return style == Go ? "(" + e + ").(int)" : e; }  // Go: an `any` result
  std::string mem(const std::string& n) const {
    switch (style) {
      case Ruby: case Lua: return "Mem.new(" + n + ")";
      case Python: return "Mem(" + n + ")";
      case Js: case Php: return "new Mem(" + n + ")";
      case Go: return "NewMem(" + n + ")";
    }
    return "";
  }
  std::string m(const std::string& obj, std::string name, const std::string& args) const {
    if (style == Go) name[0] = static_cast<char>(name[0] - 'a' + 'A');
    return obj + (style == Lua ? ":" : style == Php ? "->" : ".") + name + "(" + args + ")";
  }
  std::string decl(const std::string& var, const std::string& expr) const {  // one statement that defines VAR
    switch (style) {
      case Ruby: case Python: case Php: return var + " = " + expr;
      case Lua: return "local " + var + " = " + expr;
      case Js: return "var " + var + " = " + expr;
      case Go: return var + " := " + expr;
    }
    return "";
  }
  // Statements that define VAR as EXPR, then run BODY (statements), then give RESULT.
  std::string prog(const std::string& var, const std::string& expr, const std::string& body, const std::string& result) const {
    const std::string b = body.empty() ? "" : body + "; ";
    switch (style) {
      case Ruby: case Python: return var + " = " + expr + "; " + b + result;
      case Lua: return "local " + var + " = " + expr + "; " + b + "return " + result;
      case Js: return "var " + var + " = " + expr + "; " + b + result;
      case Go: return var + " := " + expr + "; " + b + result;
      case Php: return "<?php " + var + " = " + expr + "; " + b + "return " + result + ";";
    }
    return "";
  }
  const char* var_prefix() const { return style == Php ? "$" : ""; }
  // The code that evaluates CODE, an expression or (from prog) a program.
  std::string code(const std::string& c) const {
    if (style != Php || c.rfind("<?php", 0) == 0) return c;
    return "return " + c + ";";
  }
};

static bool raises(Context& ctx, const Lg& lg, const std::string& code, const char* what) {
  try {
    ctx.eval_void(lg.id, lg.code(code));
  } catch (const std::exception& e) {  // a bound function's own exception comes back as itself, a script's as ScriptError
    if (std::strstr(e.what(), what)) return true;
    std::printf("  [%s] %s: unexpected error: %s\n", lg.id, code.c_str(), e.what());
    return false;
  }
  return false;
}

static void run(const Lg& lg) {
  g_lang = lg.id;
  Context ctx;
  nfcpoly::bind_sys(ctx);
  const char* id = lg.id;
  auto num = [&](const std::string& code) { g_code = lg.code(code); return ctx.eval<long long>(id, g_code); };
  auto str = [&](const std::string& code) { g_code = lg.code(code); return ctx.eval<std::string>(id, g_code); };
  static int serial = 0;
  auto var = [&] { return lg.var_prefix() + ("v" + std::to_string(++serial)); };  // a fresh variable name per program (Go and JS redeclare otherwise)

#if defined(__linux__)
  const std::string libc = "\"libc.so.6\"";
  // ---- system calls ----
  CHECK(num("syscall(syscall_nr(\"getpid\"))") == static_cast<long long>(getpid()));
  CHECK(num("syscall_nr(\"getpid\")") > 0);
  CHECK(raises(ctx, lg, "syscall_nr(\"no_such_call\")", "unknown system call 'no_such_call'"));
  CHECK(num("syscall(syscall_nr(\"close\"), 987654)") == -EBADF);  // the kernel's -errno
  CHECK(num("native_error()") == EBADF);
  CHECK(str("strerror(" + std::to_string(EBADF) + ")") == std::strerror(EBADF));
  int fds[2];
  CHECK(pipe(fds) == 0);
  const std::string rfd = std::to_string(fds[0]), wfd = std::to_string(fds[1]);
  // a string argument is passed as a pointer to its bytes
  CHECK(num("syscall(syscall_nr(\"write\"), " + wfd + ", \"hello\", 5)") == 5);
  char buf[16] = {};
  CHECK(read(fds[0], buf, sizeof buf) == 5 && std::string(buf, 5) == "hello");
  if (lg.classes) {
    // an output buffer is a Mem
    CHECK(write(fds[1], "world", 5) == 5);
    std::string v = var();
    CHECK(str(lg.prog(v, lg.mem("8"), "syscall(syscall_nr(\"read\"), " + rfd + ", " + v + ", 8)", lg.m(v, "read", "0, 5"))) == "world");
    // pipe2 writes two ints into the Mem; then the script uses its own pipe
    v = var();
    CHECK(str(lg.prog(v, lg.mem("8"),
                      "syscall(syscall_nr(\"pipe2\"), " + v + ", 0); syscall(syscall_nr(\"write\"), " + lg.m(v, "get", "4, \"i32\"") +
                          ", \"xyz\", 3); syscall(syscall_nr(\"read\"), " + lg.m(v, "get", "0, \"i32\"") + ", " + v + ", 3)",
                      lg.m(v, "read", "0, 3"))) == "xyz");
  }
  close(fds[0]);
  close(fds[1]);

  // ---- the generated tables: constants and layouts of this target's headers ----
  CHECK(num("sys_const(\"O_CREAT\")") == O_CREAT);
  CHECK(num("sys_const(\"O_DIRECTORY\")") == O_DIRECTORY);  // differs between x86-64 and AArch64
  CHECK(num("sys_const(\"AT_FDCWD\")") == AT_FDCWD);
  CHECK(num("sys_const(\"EPOLLIN\")") == EPOLLIN);
  CHECK(num("sys_const(\"EBADF\")") == EBADF);
  CHECK(num("sys_sizeof(\"stat\")") == static_cast<long long>(sizeof(struct stat)));
  CHECK(num("sys_offsetof(\"stat\", \"st_size\")") == static_cast<long long>(offsetof(struct stat, st_size)));
  CHECK(num("sys_sizeof(\"stat\", \"st_size\")") == static_cast<long long>(sizeof(((struct stat*)nullptr)->st_size)));
  CHECK(num("sys_sizeof(\"epoll_event\")") == static_cast<long long>(sizeof(struct epoll_event)));  // packed on x86-64
  CHECK(raises(ctx, lg, "sys_const(\"NO_SUCH_CONSTANT\")", "unknown constant 'NO_SUCH_CONSTANT'"));
  CHECK(raises(ctx, lg, "sys_sizeof(\"no_such_struct\")", "unknown struct 'no_such_struct'"));
  CHECK(raises(ctx, lg, "sys_offsetof(\"stat\", \"no_field\")", "unknown field 'stat.no_field'"));
  if (lg.classes) {  // openat + fstat + close, with the flags and the layout from the tables
    char path[] = "/tmp/nfcpoly-sys-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0 && write(fd, std::string(1234, 'x').data(), 1234) == 1234);
    close(fd);
    std::string v = var();
    std::string open = "syscall(syscall_nr(\"openat\"), sys_const(\"AT_FDCWD\"), \"" + std::string(path) +
                       "\", sys_const(\"O_RDONLY\") + sys_const(\"O_CLOEXEC\"))";
    CHECK(num(lg.prog(v, lg.mem("sys_sizeof(\"stat\")"),
                      lg.decl(v + "fd", open) + "; syscall(syscall_nr(\"fstat\"), " + v + "fd, " + v + "); syscall(syscall_nr(\"close\"), " + v + "fd)",
                      lg.m(v, "get", "sys_offsetof(\"stat\", \"st_size\"), \"i64\""))) == 1234);
    unlink(path);
  }

  // ---- native calls ----
  CHECK(num("native_call(" + libc + ", \"strlen\", \"u64\", \"hello\")") == 5);
  CHECK(num("native_call(" + lg.nil() + ", \"strlen\", \"i32\", \"hi\")") == 2);  // nil: the program's own symbols
  setenv("NFCPOLY_SYS_TEST", "yes", 1);
  CHECK(str("native_call(" + libc + ", \"getenv\", \"str\", \"NFCPOLY_SYS_TEST\")") == "yes");
  CHECK(ctx.eval_value(id, lg.code("native_call(" + libc + ", \"getenv\", \"str\", \"NFCPOLY_SYS_NOT_SET\")")).is_nil());
  CHECK(str("mem_cstr(native_call(" + libc + ", \"getenv\", \"ptr\", \"NFCPOLY_SYS_TEST\"))") == "yes");
  CHECK(str("mem_read(native_call(" + libc + ", \"getenv\", \"ptr\", \"NFCPOLY_SYS_TEST\"), 2)") == "ye");
  CHECK(num("native_call(" + libc + ", \"close\", \"i32\", 987654)") == -1);
  CHECK(num("native_error()") == EBADF);
  CHECK(num("native_call(" + libc + ", \"abs\", \"i32\", -7)") == 7);
  CHECK(num("native_call(" + libc + ", \"labs\", \"i64\", -4000000000)") == 4000000000LL);
  CHECK(num("native_call(" + libc + ", \"atoi\", \"i32\", \"-12\")") == -12);
  CHECK(num("native_call(" + libc + ", \"abs\", \"u8\", -1)") == 1);
  // all twelve arguments arrive: snprintf is variadic, so the check uses a fixed-arity function of many arguments instead
  CHECK(num("native_call(" + libc + ", \"strtol\", \"i64\", \"  ff\", 0, 16)") == 255);
  CHECK(raises(ctx, lg, "native_call(" + libc + ", \"abs\", \"i32\", 1.5)", "is a float"));
  CHECK(raises(ctx, lg, "native_call(" + libc + ", \"abs\", \"f99\", 1)", "unknown return type 'f99'"));
  CHECK(raises(ctx, lg, "native_call(" + libc + ", \"no_such_function_xyz\", \"i32\")", "no function 'no_such_function_xyz'"));
  CHECK(raises(ctx, lg, "native_call(\"libno-such-lib.so\", \"f\", \"i32\")", "cannot load 'libno-such-lib.so'"));
  if (lg.classes) {
    std::string v = var();
    CHECK(str(lg.prog(v, lg.mem("4"), "native_call(" + libc + ", \"memcpy\", \"ptr\", " + v + ", \"abc\", 3)", lg.m(v, "cstr", "0"))) == "abc");
    v = var();
    CHECK(num(lg.prog(v, lg.mem("4"), "", lg.as_int("native_call(" + libc + ", \"memset\", \"ptr\", " + v + ", 65, 2)") + " - " + lg.m(v, "addr", ""))) == 0);
    v = var();  // qsort-free use of a pointer stored inside memory: a char* in a Mem, read back through mem_cstr
    CHECK(str(lg.prog(v, lg.mem("8"), lg.m(v, "set", "0, \"ptr\", native_call(" + libc + ", \"getenv\", \"ptr\", \"NFCPOLY_SYS_TEST\")"),
                      "mem_cstr(" + lg.m(v, "get", "0, \"ptr\"") + ")")) == "yes");
  }
#elif defined(_WIN32)
  // ---- Win32 ----
  CHECK(num("win32_call(\"kernel32\", \"GetCurrentProcessId\", \"u32\")") == static_cast<long long>(GetCurrentProcessId()));
  CHECK(num("native_call(\"kernel32.dll\", \"GetCurrentProcessId\", \"u32\")") == static_cast<long long>(GetCurrentProcessId()));
  SetEnvironmentVariableA("NFCPOLY_SYS_TEST", "yes");
  CHECK(ctx.eval<bool>(id, lg.code("win32_call(\"kernel32\", \"SetEnvironmentVariableA\", \"bool\", \"NFCPOLY_SYS_SET\", \"from script\")")));
  char got[64] = {};
  CHECK(GetEnvironmentVariableA("NFCPOLY_SYS_SET", got, sizeof got) == 11 && std::string(got) == "from script");
  CHECK(num("win32_call(\"kernel32\", \"CloseHandle\", \"i32\", 0)") == 0);
  CHECK(num("win32_last_error()") == ERROR_INVALID_HANDLE);
  CHECK(str("strerror(6)").find("handle") != std::string::npos);
  CHECK(num("win32_call(\"kernel32\", \"lstrlenA\", \"i32\", \"hello\")") == 5);
  CHECK(num("win32_call(\"kernel32\", \"lstrlenW\", \"i32\", mem_wstr(\"h\xC3\xA9llo\"))") == 5);
  CHECK(raises(ctx, lg, "win32_call(\"kernel32\", \"NoSuchFunctionXyz\", \"i32\")", "no function 'NoSuchFunctionXyz'"));
  CHECK(raises(ctx, lg, "win32_call(\"no-such-dll-xyz\", \"f\", \"i32\")", "cannot load 'no-such-dll-xyz'"));
  if (lg.classes) {
    std::string v = var();
    CHECK(str(lg.prog(v, lg.mem("64"), "win32_call(\"kernel32\", \"GetEnvironmentVariableA\", \"u32\", \"NFCPOLY_SYS_TEST\", " + v + ", 64)",
                      lg.m(v, "cstr", "0"))) == "yes");
    v = var();
    CHECK(str(lg.prog(v, lg.mem("128"), "win32_call(\"kernel32\", \"GetEnvironmentVariableW\", \"u32\", mem_wstr(\"NFCPOLY_SYS_TEST\"), " + v + ", 64)",
                      lg.m(v, "wstr", "0"))) == "yes");
    v = var();  // SYSTEMTIME: eight WORDs
    CHECK(num(lg.prog(v, lg.mem("16"), "win32_call(\"kernel32\", \"GetSystemTime\", \"void\", " + v + ")", lg.m(v, "get", "0, \"u16\""))) >= 2024);
  }
  CHECK(str("win32_call(\"kernel32\", \"GetCommandLineW\", \"wstr\")").size() > 0);
#if defined(NFCPOLY_SYS_WIN32_META)
  // ---- the Win32 API from Microsoft's metadata: the DLL, the types and the calling convention come from the table ----
  CHECK(num("win32_const(\"MB_OK\")") == MB_OK);
  CHECK(num("win32_const(\"MB_ICONERROR\")") == MB_ICONERROR);
  CHECK(num("win32_const(\"ERROR_INVALID_HANDLE\")") == ERROR_INVALID_HANDLE);
  CHECK(num("win32_const(\"WM_CLOSE\")") == WM_CLOSE);
  CHECK((num("win32_const(\"GENERIC_READ\")") & 0xFFFFFFFFLL) == 0x80000000LL);
  CHECK(raises(ctx, lg, "win32_const(\"NO_SUCH_CONSTANT_XYZ\")", "unknown constant 'NO_SUCH_CONSTANT_XYZ'"));
  CHECK(num("win32(\"GetCurrentProcessId\")") == static_cast<long long>(GetCurrentProcessId()));
  CHECK(num("win32(\"lstrlenA\", \"hello\")") == 5);
  CHECK(num("win32(\"lstrlenW\", \"h\xC3\xA9llo\")") == 5);  // a string for a PCWSTR parameter is converted to UTF-16
  CHECK(num("win32(\"CloseHandle\", 0)") == 0);
  CHECK(num("win32_last_error()") == ERROR_INVALID_HANDLE);
  CHECK(str("win32_fn(\"MessageBoxW\")").find("MessageBoxW(ptr, pwstr, pwstr, u32) -> i32") != std::string::npos);
  CHECK(str("win32_fn(\"GetLastError\")").find("() -> u32") != std::string::npos);
  CHECK(raises(ctx, lg, "win32(\"GetCurrentProcessId\", 1)", "takes 0 arguments"));
  CHECK(raises(ctx, lg, "win32(\"NoSuchFunctionXyz\")", "unknown function 'NoSuchFunctionXyz'"));
  if (lg.classes) {
    std::string v = var();
    CHECK(str(lg.prog(v, lg.mem("128"), "win32(\"GetEnvironmentVariableW\", \"NFCPOLY_SYS_TEST\", " + v + ", 64)",
                      lg.m(v, "wstr", "0"))) == "yes");
    v = var();  // a struct through a pointer: GetSystemTimeAsFileTime fills a FILETIME
    CHECK(num(lg.prog(v, lg.mem("8"), "win32(\"GetSystemTimeAsFileTime\", " + v + ")", lg.m(v, "get", "0, \"i64\""))) > 0);
  }
#endif
#endif

  // ---- Mem ----
  if (lg.classes) {
    std::string v = var();
    CHECK(num(lg.prog(v, lg.mem("8"), lg.m(v, "set", "0, \"i32\", -2"), lg.m(v, "get", "0, \"u32\""))) == 4294967294LL);
    v = var();
    CHECK(num(lg.prog(v, lg.mem("8"), lg.m(v, "set", "0, \"i32\", -2"), lg.m(v, "get", "0, \"i8\""))) == -2);
    v = var();
    CHECK(num(lg.prog(v, lg.mem("8"), lg.m(v, "set", "1, \"u16\", 0x1234"), lg.m(v, "get", "1, \"u16\""))) == 0x1234);
    v = var();
    CHECK(ctx.eval<double>(id, lg.code(lg.prog(v, lg.mem("8"), lg.m(v, "set", "0, \"f64\", 1.5"), lg.m(v, "get", "0, \"f64\"")))) == 1.5);
    v = var();
    CHECK(ctx.eval<double>(id, lg.code(lg.prog(v, lg.mem("8"), lg.m(v, "set", "4, \"f32\", 0.25"), lg.m(v, "get", "4, \"f32\"")))) == 0.25);
    v = var();
    CHECK(num(lg.prog(v, lg.mem("8"), lg.m(v, "set", "0, \"i64\", -5"), lg.m(v, "get", "0, \"i64\""))) == -5);
    v = var();
    CHECK(num(lg.prog(v, lg.mem("3"), "", lg.m(v, "size", ""))) == 3);
    v = var();
    CHECK(num(lg.prog(v, lg.mem("16"), "", lg.m(v, "get", "8, \"u64\""))) == 0);  // zero-filled
    v = var();
    CHECK(str(lg.prog(v, lg.mem("8"), lg.m(v, "write", "2, \"hey\""), lg.m(v, "read", "2, 3"))) == "hey");
    v = var();
    CHECK(raises(ctx, lg, lg.prog(v, lg.mem("8"), "", lg.m(v, "get", "6, \"u32\"")), "outside the 8 bytes"));
    v = var();
    CHECK(raises(ctx, lg, lg.prog(v, lg.mem("8"), "", lg.m(v, "write", "6, \"abc\"")), "outside the 8 bytes"));
    v = var();
    CHECK(raises(ctx, lg, lg.prog(v, lg.mem("8"), "", lg.m(v, "get", "-1, \"u8\"")), "outside"));
    v = var();
    CHECK(raises(ctx, lg, lg.prog(v, lg.mem("8"), "", lg.m(v, "get", "0, \"u128\"")), "unknown type 'u128'"));
    CHECK(raises(ctx, lg, lg.mem("-1"), "negative size"));
    CHECK(str(lg.m("mem_str(\"abc\")", "cstr", "0")) == "abc");
    CHECK(num(lg.m("mem_str(\"abc\")", "size", "")) == 4);
    // UTF-16: é is one unit, U+1F600 two
    CHECK(num(lg.m("mem_wstr(\"h\xC3\xA9llo\xF0\x9F\x98\x80\")", "size", "")) == 16);
    CHECK(str(lg.m("mem_wstr(\"h\xC3\xA9llo\xF0\x9F\x98\x80\")", "wstr", "0")) == "h\xC3\xA9llo\xF0\x9F\x98\x80");
    v = var();  // the Mem must stay referenced while its address is used (a temporary may be freed at once: Python)
    CHECK(str(lg.prog(v, "mem_wstr(\"ab\")", "", "mem_wcstr(" + lg.m(v, "addr", "") + ")")) == "ab");
    CHECK(num(lg.m("mem_wstr(\"\xC3\xA9\")", "get", "0, \"u16\"")) == 0xE9);
    CHECK(num(lg.m("mem_wstr(\"\xF0\x9F\x98\x80\")", "get", "0, \"u16\"")) == 0xD83D);
    CHECK(num(lg.m("mem_wstr(\"\xF0\x9F\x98\x80\")", "get", "2, \"u16\"")) == 0xDE00);
  }
}

static void run_all();
int main() {
  try {
    run_all();
  } catch (const std::exception& e) {
    std::printf("FAIL [%s] uncaught exception: %s\n  in: %s\n", g_lang, e.what(), g_code.c_str());
    return 1;
  }
  if (failures) {
    std::printf("%d of %d checks failed\n", failures, checks);
    return 1;
  }
  std::printf("all %d checks passed\n", checks);
  return 0;
}

static void run_all() {
#ifdef TEST_RUBY
  run({"ruby", Lg::Ruby});
#endif
#ifdef TEST_LUA
  run({"lua", Lg::Lua});
#endif
#ifdef TEST_PYTHON
  run({"python", Lg::Python});
#endif
#ifdef TEST_AST
  run({"ast", Lg::Lua});
#endif
#ifdef TEST_JS
  run({"js", Lg::Js});
#endif
#ifdef TEST_GO
  run({"go", Lg::Go});
#endif
#ifdef TEST_ASTRO
  run({"astro", Lg::Lua, false});
#endif
#ifdef TEST_PHP
  run({"php", Lg::Php});
#endif
  {  // without bind_sys a script has none of it
    Context ctx;
#ifdef TEST_LUA
    g_lang = "lua (not bound)";
    CHECK(ctx.eval<std::string>("lua", "return type(syscall) .. type(native_call) .. type(Mem)") == "nilnilnil");
#endif
#ifdef TEST_PYTHON
    g_lang = "python (not bound)";
    CHECK(!ctx.eval<bool>("python", "'native_call' in globals() or 'Mem' in globals()"));
#endif
#ifdef TEST_PHP
    g_lang = "php (not bound)";
    CHECK(!ctx.eval<bool>("php", "return function_exists('native_call') || class_exists('Mem', false);"));
#endif
  }
}
