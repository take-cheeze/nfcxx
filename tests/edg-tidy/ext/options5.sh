# CheckOptions against clang-tidy 23: the expected lines are its own.
mkdir -p "$TMP/options5"
options5_case() {
  local label="$1" check="$2" file="$3" std="$4" options="$5" got want
  want="$(cat)"
  got="$("$BIN" --checks="-*,$check" --config="{CheckOptions: {$options}}" --semantic "$TMP/options5/$file" -- -std="$std" 2>/dev/null |
    grep -E ': (warning|error): ' | sed "s#^[^:]*/$file:##;s/: warning: /: /;s/ \[[^ ]*\]$//" | LC_ALL=C sort)" || true
  assert_eq "options5 $label" "$got" "$(LC_ALL=C sort <<<"$want")"
}
cat > "$TMP/options5/uam.cc" <<'XEOF'
#include <utility>
#include <string>
#include <string_view>
void release(std::string &&);
void release(std::string &);
void revive(std::string &);
void close_it(int &);
struct H { void Reset(); void use(); void drop(); };
namespace ns { void Free(std::string &s); void again(std::string &s); }
void take(std::string);
void f() {
  std::string a; std::string b; std::string c; std::string d;
  take(std::move(a));
  revive(a);
  take(a);
  ns::Free(b);
  take(b);
  H h;
  h.drop();
  h.use();
  take(std::move(c));
  ns::again(c);
  take(c);
  H g;
  H g2 = std::move(g);
  g.Reset();
  g.use();
  ns::Free(d);
  ns::again(d);
  take(d);
}
XEOF
cat > "$TMP/options5/locks.cc" <<'XEOF'
#include <coroutine>
#include <mutex>
struct Task { struct promise_type { Task get_return_object() { return {}; } std::suspend_never initial_suspend() { return {}; } std::suspend_never final_suspend() noexcept { return {}; } void return_void() {} void unhandled_exception() {} }; };
namespace my { template <class T = int> struct Guard { Guard(T) {} ~Guard() {} }; struct Aw { bool await_ready(); void await_suspend(std::coroutine_handle<>); void await_resume(); }; Aw ok(); Aw bad(); }
std::mutex m;
Task f() {
  my::Guard<int> g(1);
  co_await std::suspend_never{};
}
Task g() {
  std::lock_guard<std::mutex> g(m);
  co_await std::suspend_never{};
}
Task h() {
  std::lock_guard<std::mutex> g(m);
  co_await my::ok();
  co_await my::bad();
}
XEOF
cat > "$TMP/options5/raii.cc" <<'XEOF'
#include <coroutine>
#include <mutex>
struct Task { struct promise_type { Task get_return_object() { return {}; } std::suspend_never initial_suspend() { return {}; } std::suspend_never final_suspend() noexcept { return {}; } void return_void() {} void unhandled_exception() {} }; };
namespace my { struct Guard { Guard(int) {} ~Guard() {} }; struct Aw { bool await_ready(); void await_suspend(std::coroutine_handle<>); void await_resume(); }; Aw ok(); Aw bad(); }
std::mutex m;
Task f() {
  my::Guard g(1);
  co_await std::suspend_never{};
}
Task g() {
  std::lock_guard<std::mutex> g(m);
  co_await std::suspend_never{};
}
Task h() {
  std::lock_guard<std::mutex> g(m);
  co_await my::ok();
  co_await my::bad();
}
XEOF
cat > "$TMP/options5/enum.cc" <<'XEOF'
enum E { A = 1, B = 2 };
namespace n { enum F { C = 1 }; }
bool f(E e, n::F x) { bool a = e; bool b = x; return a && b; }
XEOF
cat > "$TMP/options5/vec.cc" <<'XEOF'
#include <vector>
#include <deque>
namespace my { template <class T> struct Vec { void push_back(const T &); }; }
void f(int n) {
  std::vector<int> a; for (int i = 0; i < n; i++) a.push_back(i);
  my::Vec<int> b; for (int i = 0; i < n; i++) b.push_back(i);
  std::deque<int> c; for (int i = 0; i < n; i++) c.push_back(i);
}
XEOF
cat > "$TMP/options5/raw.cc" <<'XEOF'
#include <cstring>
struct N { virtual void f(); int a; };
void myset(void *, int, unsigned long);
namespace z { void mycpy(void *, const void *, unsigned long); }
void f() { N a, b; memset(&a, 0, sizeof(N)); memcpy(&a, &b, sizeof(N)); myset(&a, 0, sizeof(N)); z::mycpy(&a, &b, sizeof(N)); }
XEOF
cat > "$TMP/options5/print.cc" <<'XEOF'
#include <cstdio>
#include <string>
void my_printf(const char *, ...);
void my_fprintf(FILE *, const char *, ...);
namespace lib { void say(const char *, ...); std::string fmt(const char *, ...); }
namespace absl { std::string StrFormat(const char *, ...); }
void f(int n) {
  printf("a %d\n", n);
  my_printf("b %d", n);
  my_fprintf(stderr, "c %d\n", n);
  lib::say("d %d", n);
  std::string s = lib::fmt("e %d", n);
  std::string t = absl::StrFormat("f %d", n);
}
XEOF
cat > "$TMP/options5/smart.cc" <<'XEOF'
#include <string>
#include <vector>
#include <memory>
namespace std { }
struct S { int a; int b; S() = default; S(int x) : a(x), b(x) {} };
struct P { int a; };
#define WRAP(x) x
void f() {
  std::unique_ptr<int> a(new int(1));
  std::unique_ptr<int> b(new int);
  std::unique_ptr<int> c(new int());
  std::unique_ptr<S> d(new S);
  std::unique_ptr<S> e(new S());
  std::unique_ptr<P> g(new P);
  std::unique_ptr<P> h(new P());
  std::shared_ptr<int> i(new int);
  std::shared_ptr<P> j(new P{1});
  a.reset(new int(2));
  a.reset(new int);
  WRAP(std::unique_ptr<int> m(new int(1)));
}
XEOF
options5_case use-after-move bugprone-use-after-move uam.cc c++17 \
  "bugprone-use-after-move.InvalidationFunctions: '::ns::Free;::H::drop', bugprone-use-after-move.ReinitializationFunctions: '::revive;::ns::again;::H::Reset'" <<'XEOF'
17:8: 'b' used after it was invalidated by 'Free'
20:3: 'h' used after it was invalidated by 'drop'
XEOF
options5_case lock-guards cppcoreguidelines-no-suspend-with-lock locks.cc c++20 \
  "cppcoreguidelines-no-suspend-with-lock.LockGuards: '::my::Guard'" <<'XEOF'
8:3: coroutine suspended with lock 'g' held
XEOF
options5_case raii-types misc-coroutine-hostile-raii raii.cc c++20 \
  "misc-coroutine-hostile-raii.RAIITypesList: 'my::Guard'" <<'XEOF'
7:13: 'g' persists across a suspension point of coroutine
XEOF
options5_case enum-ignore-list bugprone-non-zero-enum-to-bool-conversion enum.cc c++17 \
  "bugprone-non-zero-enum-to-bool-conversion.EnumIgnoreList: 'n::F'" <<'XEOF'
3:32: conversion of 'E' into 'bool' will always return 'true', enum doesn't have a zero-value enumerator
XEOF
options5_case vector-like performance-inefficient-vector-operation vec.cc c++17 \
  "performance-inefficient-vector-operation.VectorLikeClasses: '::my::Vec;::std::deque'" <<'XEOF'
6:47: 'push_back' is called inside a loop; consider pre-allocating the container capacity before the loop
7:50: 'push_back' is called inside a loop; consider pre-allocating the container capacity before the loop
XEOF
options5_case raw-memory-names bugprone-raw-memory-call-on-non-trivial-type raw.cc c++17 \
  "bugprone-raw-memory-call-on-non-trivial-type.MemSetNames: '::myset', bugprone-raw-memory-call-on-non-trivial-type.MemCpyNames: '::z::mycpy'" <<'XEOF'
5:20: calling 'memset' on a non-trivially default constructible class is undefined
5:46: calling 'memcpy' on a non-trivially copyable class is undefined
5:73: calling 'myset' on a non-trivially default constructible class is undefined
5:98: calling 'mycpy' on a non-trivially copyable class is undefined
XEOF
options5_case print-functions modernize-use-std-print print.cc c++23 \
  "modernize-use-std-print.PrintfLikeFunctions: 'my_printf;::lib::say', modernize-use-std-print.FprintfLikeFunctions: 'my_fprintf', modernize-use-std-print.ReplacementPrintFunction: 'my::print', modernize-use-std-print.ReplacementPrintlnFunction: 'my::println'" <<'XEOF'
9:3: use 'my::print' instead of 'my_printf'
10:3: use 'my::println' instead of 'my_fprintf'
11:3: use 'my::print' instead of 'say'
XEOF
options5_case format-functions modernize-use-std-format print.cc c++23 \
  "modernize-use-std-format.StrFormatLikeFunctions: '::lib::fmt', modernize-use-std-format.ReplacementFormatFunction: 'my::format'" <<'XEOF'
12:19: use 'my::format' instead of 'fmt'
XEOF
options5_case smart-default modernize-make-unique smart.cc c++17 "" <<'XEOF'
9:24: use std::make_unique instead
11:24: use std::make_unique instead
12:22: use std::make_unique instead
13:22: use std::make_unique instead
14:22: use std::make_unique instead
15:22: use std::make_unique instead
18:5: use std::make_unique instead
XEOF
options5_case smart-default-init modernize-make-unique smart.cc c++17 "modernize-make-unique.IgnoreDefaultInitialization: false" <<'XEOF'
9:24: use std::make_unique instead
11:24: use std::make_unique instead
12:22: use std::make_unique instead
13:22: use std::make_unique instead
14:22: use std::make_unique instead
15:22: use std::make_unique instead
18:5: use std::make_unique instead
10:24: use std::make_unique instead
19:5: use std::make_unique instead
XEOF
options5_case smart-function modernize-make-unique smart.cc c++17 "modernize-make-unique.MakeSmartPtrFunction: 'my::make'" <<'XEOF'
9:24: use my::make instead
11:24: use my::make instead
12:22: use my::make instead
13:22: use my::make instead
14:22: use my::make instead
15:22: use my::make instead
18:5: use my::make instead
XEOF
options5_case smart-macros modernize-make-unique smart.cc c++17 "modernize-make-unique.IgnoreMacros: false" <<'XEOF'
9:24: use std::make_unique instead
11:24: use std::make_unique instead
12:22: use std::make_unique instead
13:22: use std::make_unique instead
14:22: use std::make_unique instead
15:22: use std::make_unique instead
18:5: use std::make_unique instead
20:29: use std::make_unique instead
XEOF
cp "$TMP/options5/smart.cc" "$TMP/options5/fix.cc"
"$BIN" --checks='-*,modernize-make-unique' --config="{CheckOptions: {modernize-make-unique.MakeSmartPtrFunction: 'my::make', modernize-make-unique.MakeSmartPtrFunctionHeader: 'my.h'}}" --fix "$TMP/options5/fix.cc" -- -std=c++17 >/dev/null 2>&1 || true
assert_eq "options5 smart header" "$(grep -c '#include "my.h"' "$TMP/options5/fix.cc")" 1
assert_contains "options5 smart function fix" "$(cat "$TMP/options5/fix.cc")" "= my::make<int>(1)"
cat > "$TMP/options5/lines.cc" <<'XEOF'
void f() {
  int a = 1;
  a++;
  int b = 2;

  b++;
  int c = 3;
  int d;
}
XEOF
cat > "$TMP/options5/ns.cc" <<'XEOF'
namespace aaa {
int a;
int b;
int c;
int d;
int e;
int f;
int g;
int h;
int i;
int j;
int k;
int l;
}
namespace bbb {
int a;
int b;
int c;
int d;
int e;
int f;
int g;
int h;
int i;
int j;
int k;
int l;
} // namespace
XEOF
cat > "$TMP/options5/del.cc" <<'XEOF'
#include <memory>
void f(std::unique_ptr<int> &p) { delete p.release(); }
XEOF
cat > "$TMP/options5/this.cc" <<'XEOF'
#include <functional>
namespace my { template <class T> struct Fn { Fn() {} template <class F> Fn(F) {} template <class F> Fn &operator=(F) { return *this; } }; template <class F, class... A> int bind(F, A...) { return 0; } }
struct S { my::Fn<void()> a; int b; int x; void m(); S() : a([this] { m(); }), b(my::bind(&S::m, this)) {} };
XEOF
options5_case line-count readability-identifier-length lines.cc c++17 \
  "readability-identifier-length.LineCountThreshold: 2" <<'XEOF'
4:7: variable name 'b' is too short, expected at least 3 characters
XEOF
options5_case allow-omitting llvm-namespace-comment ns.cc c++17 \
  "llvm-namespace-comment.AllowOmittingNamespaceComments: true" <<'XEOF'
28:2: namespace 'bbb' ends with a comment that refers to a wrong namespace ''
XEOF
options5_case prefer-reset readability-uniqueptr-delete-release del.cc c++17 \
  "readability-uniqueptr-delete-release.PreferResetCall: true" <<'XEOF'
2:35: prefer 'reset()' to reset 'unique_ptr<>' objects
XEOF
options5_case function-wrappers bugprone-capturing-this-in-member-variable this.cc c++17 \
  "bugprone-capturing-this-in-member-variable.FunctionWrapperTypes: '::my::Fn'" <<'XEOF'
3:62: 'this' captured by a lambda and stored in a class member variable; disable implicit class copying/moving to prevent potential use-after-free
XEOF
