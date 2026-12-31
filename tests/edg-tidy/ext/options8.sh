# CheckOptions against clang-tidy 23: the expected lines and fixed text are its own.
mkdir -p "$TMP/options8"
options8_case() {
  local label="$1" check="$2" file="$3" std="$4" options="$5" extra="$6" fix="$7" got want dir
  want="$(cat)"
  dir="$TMP/options8/run"
  rm -rf "${dir:?}"; mkdir -p "$dir"; cp "$TMP/options8/src/"* "$dir/"
  got="$("$BIN" --checks="-*,$check" --config="{CheckOptions: {$options}}" --semantic ${fix:+--fix} "$dir/$file" -- -std="$std" $extra -I"$dir" 2>/dev/null |
    grep -E ': (warning|error): ' | sed "s#^$dir/##;s/ \[[^ ]*\]$//" | LC_ALL=C sort)" || true
  if [ -n "$fix" ]; then got="$got
--- fixed
$(cat "$dir/$file")"; fi
  assert_eq "options8 $label" "$got" "$want"
}
mkdir -p "$TMP/options8/src"
cat > "$TMP/options8/src/foo.h" <<'XEOF'
struct S { S(); S(const S&); S(S&&); ~S(); };
XEOF
cat > "$TMP/options8/src/bar.h" <<'XEOF'
XEOF
cat > "$TMP/options8/src/foo_test.cc" <<'XEOF'
#include "foo.h"
#include "bar.h"
struct A { S s; A(const S &v) : s(v) {} };
XEOF
cat > "$TMP/options8/src/mu.cc" <<'XEOF'
#include <memory>
#include <vector>
#include <string>
#include "foo.h"
#include "bar.h"
namespace n { struct P { P(int,int); P(); }; }
void f() {
  std::shared_ptr<std::vector<int>> v(new std::vector<int>());
  std::unique_ptr<n::P> u(new n::P(1,2));
  std::shared_ptr<int> r; r.reset(new int(2));
  std::unique_ptr<int> q; q.reset(new int);
  auto a = std::shared_ptr<n::P>(new n::P);
  auto b = std::unique_ptr<std::string>(new std::string("x"));
  u = std::unique_ptr<n::P>(new n::P());
}
XEOF
cat > "$TMP/options8/src/mm.cc" <<'XEOF'
#include "foo.h"
#include "bar.h"
#include <initializer_list>
#include <utility>
namespace std { template<class T> const T& max(const T&, const T&); template<class T> T max(initializer_list<T>); }
int f(int a,int b,int c) { return std::max(a, std::max(b, c)); }
XEOF
cat > "$TMP/options8/src/dk.cc" <<'XEOF'
#include <mutex>
#include <coroutine>
struct aw { bool await_ready(); void await_suspend(std::coroutine_handle<>); void await_resume(); };
struct safe : aw {};
namespace my { aw make(); }
struct task { struct promise_type { task get_return_object(); std::suspend_never initial_suspend(); std::suspend_never final_suspend() noexcept; void return_void(); void unhandled_exception(); }; };
struct [[clang::scoped_lockable]] L { L(); ~L(); };
task f() { std::lock_guard<std::mutex> g(*(std::mutex*)0); co_await safe{}; }
task h() { L l; co_await safe{}; co_await aw{}; }
task i() { L l; co_await my::make(); }
XEOF
cat > "$TMP/options8/src/fs.cc" <<'XEOF'
#define IF(x) if (x) {}
#define TWO a = 0; a = 1;
#define COUNT(a) a; a;
void f(int x) { IF(x) IF(x) }
void g(int a) { TWO }
void h(int x) { if (x) { x++; } }
void k(int x) { COUNT(x++) }
XEOF
cat > "$TMP/options8/src/mc.cc" <<'XEOF'
#include <cstring>
namespace my { void* mc(void*, const void*, unsigned long); void* ms(void*, int, unsigned long); int cm(const void*, const void*, unsigned long); }
struct S { virtual ~S(); int x; };
void f(S& a, S& b) { my::mc(&a, &b, sizeof(S)); my::ms(&a, 0, sizeof(S)); my::cm(&a, &b, sizeof(S)); std::memcpy(&a, &b, sizeof(S)); std::memset(&a, 0, sizeof(S)); std::memcmp(&a, &b, sizeof(S)); }
XEOF
cat > "$TMP/options8/src/en.cc" <<'XEOF'
enum D { d1 = 1, d2 = 2, d3 = 4, d4 = 8, d5 = 9 };
enum E { e1 = 1, e2 = 2, e3 = 4, e4 = 8, e5 = 9, e6 = 17 };
void f(D d, E e, int x) { x = d | d1; x = 1 + d; x |= e; x = d1 | d5; x = d & d; x = d | e; }
XEOF
cat > "$TMP/options8/src/oi.cc" <<'XEOF'
struct B { virtual void f(); virtual void g(int); virtual ~B(); };
template<class T> struct D : T { void f(); ~D(); void g(int) override; void h(); };
template<class T> struct E : B { void f(); void g(T); };
struct F { virtual void f(); };
void h() { D<B> d; d.f(); D<F> *p = nullptr; (void)p; E<int> e; e.g(1); }
XEOF
cat > "$TMP/options8/src/na.cc" <<'XEOF'
template<class T> void f(T v) { int x = v; x += v; (void)x; }
template<class T> struct S { void m(T v) { char c = v; (void)c; } };
void g() { f(1.5); f(2L); f(1); S<int> s; s.m(1); auto l = [](auto a) { float z = a; (void)z; }; l(2.0); }
XEOF
cat > "$TMP/options8/src/pc.cc" <<'XEOF'
#include <vector>
#include <map>
namespace my { struct V { int& operator[](int); }; struct W { int at(int); int& operator[](int); }; struct M { int operator[](); int operator[](int, int); }; }
void f(std::vector<std::vector<int>>& v, my::V a, my::W w, std::vector<int>* p, std::map<int,int> mm, my::M m, int i) {
  v[i][i+1] = 0; a[0] += 1; w[i] = 2; (*p)[i] = 3; p->operator[](i) = 4; mm[i] = 5; m[]; m[1,2]; v.operator[](i).clear();
}
XEOF
cat > "$TMP/options8/src/si.cc" <<'XEOF'
#include <immintrin.h>
void f(__m128 a, __m128 b, float* p, __m128i x) { _mm_add_ps(a, b); _mm_sub_ps(a,b); _mm_mul_ps(a,b); _mm_div_ps(a,b); _mm_load_ps(p); _mm_store_ps(p,a); _mm_max_ps(a,b); _mm_min_ps(a,b); _mm_add_epi32(x,x); _mm_mullo_epi32(x,x); _mm_sqrt_ps(a); _mm_add_ss(a,b); _mm_and_ps(a,b);}
XEOF
cat > "$TMP/options8/src/md.cc" <<'XEOF'
#include <string>
struct P { int a; int b; }; struct Q { std::string a; int b; }; struct R { P p; int b; }; struct D { int a = 0; int b; }; struct E { D d; int b; };
void f() { P p{1,2}; Q q{"a",2}; R r{{1,2},3}; E e{{1,2},3}; }
XEOF
cat > "$TMP/options8/src/dm.cc" <<'XEOF'
#include <stdlib.h>
#include "dd.h"
XEOF
cat > "$TMP/options8/src/dd.h" <<'XEOF'
#include <assert.h>
#include <stdio.h>
XEOF
options8_case "IncludeStyle llvm" modernize-pass-by-value foo_test.cc c++17 "IncludeStyle: llvm" "" "1" <<'XEOF'
foo_test.cc:3:19: warning: pass by value and use std::move
--- fixed
#include <utility>

#include "foo.h"
#include "bar.h"
struct A { S s; A(S v) : s(std::move(v)) {} };
XEOF
options8_case "IncludeStyle google" modernize-pass-by-value foo_test.cc c++17 "IncludeStyle: google" "" "1" <<'XEOF'
foo_test.cc:3:19: warning: pass by value and use std::move
--- fixed
#include "foo.h"

#include <utility>
#include "bar.h"
struct A { S s; A(S v) : s(std::move(v)) {} };
XEOF
options8_case "make-shared" modernize-make-shared mu.cc c++17 "IncludeStyle: google" "" "1" <<'XEOF'
mu.cc:10:29: warning: use std::make_shared instead
mu.cc:12:12: warning: use std::make_shared instead
mu.cc:8:37: warning: use std::make_shared instead
--- fixed
#include <memory>
#include <vector>
#include <string>
#include "foo.h"
#include "bar.h"
namespace n { struct P { P(int,int); P(); }; }
void f() {
  std::shared_ptr<std::vector<int>> v = std::make_shared<std::vector<int>>();
  std::unique_ptr<n::P> u(new n::P(1,2));
  std::shared_ptr<int> r; r = std::make_shared<int>(2);
  std::unique_ptr<int> q; q.reset(new int);
  auto a = std::make_shared<n::P>();
  auto b = std::unique_ptr<std::string>(new std::string("x"));
  u = std::unique_ptr<n::P>(new n::P());
}
XEOF
options8_case "make-unique" modernize-make-unique mu.cc c++17 "" "" "1" <<'XEOF'
mu.cc:13:12: warning: use std::make_unique instead
mu.cc:14:7: warning: use std::make_unique instead
mu.cc:9:25: warning: use std::make_unique instead
--- fixed
#include <memory>
#include <vector>
#include <string>
#include "foo.h"
#include "bar.h"
namespace n { struct P { P(int,int); P(); }; }
void f() {
  std::shared_ptr<std::vector<int>> v(new std::vector<int>());
  std::unique_ptr<n::P> u = std::make_unique<n::P>(1,2);
  std::shared_ptr<int> r; r.reset(new int(2));
  std::unique_ptr<int> q; q.reset(new int);
  auto a = std::shared_ptr<n::P>(new n::P);
  auto b = std::make_unique<std::string>("x");
  u = std::make_unique<n::P>();
}
XEOF
options8_case "min-max include" modernize-min-max-use-initializer-list mm.cc c++17 "" "" "1" <<'XEOF'
mm.cc:6:35: warning: do not use nested 'std::max' calls, use an initializer list instead
--- fixed
#include "foo.h"
#include "bar.h"
#include <algorithm>
#include <initializer_list>
#include <utility>
namespace std { template<class T> const T& max(const T&, const T&); template<class T> T max(initializer_list<T>); }
int f(int a,int b,int c) { return std::max({a, b, c}); }
XEOF
options8_case "coroutine default" misc-coroutine-hostile-raii dk.cc c++20 "" "" "" <<'XEOF'
dk.cc:10:14: warning: 'l' holds a lock across a suspension point of coroutine and could be unlocked by a different thread
dk.cc:8:40: warning: 'g' persists across a suspension point of coroutine
dk.cc:9:14: warning: 'l' holds a lock across a suspension point of coroutine and could be unlocked by a different thread
XEOF
options8_case "coroutine AllowedAwaitablesList" misc-coroutine-hostile-raii dk.cc c++20 "misc-coroutine-hostile-raii.AllowedAwaitablesList: 'safe'" "" "" <<'XEOF'
dk.cc:10:14: warning: 'l' holds a lock across a suspension point of coroutine and could be unlocked by a different thread
dk.cc:9:14: warning: 'l' holds a lock across a suspension point of coroutine and could be unlocked by a different thread
XEOF
options8_case "coroutine AllowedCallees" misc-coroutine-hostile-raii dk.cc c++20 "misc-coroutine-hostile-raii.AllowedCallees: 'my::make'" "" "" <<'XEOF'
dk.cc:8:40: warning: 'g' persists across a suspension point of coroutine
dk.cc:9:14: warning: 'l' holds a lock across a suspension point of coroutine and could be unlocked by a different thread
XEOF
options8_case "size macros true" readability-function-size fs.cc c++17 "readability-function-size.StatementThreshold: 1, readability-function-size.BranchThreshold: 0, readability-function-size.IgnoreMacros: true" "" "" <<'XEOF'
fs.cc:6:6: warning: function 'h' exceeds recommended size/complexity thresholds
XEOF
options8_case "size macros false" readability-function-size fs.cc c++17 "readability-function-size.StatementThreshold: 1, readability-function-size.BranchThreshold: 0, readability-function-size.IgnoreMacros: false" "" "" <<'XEOF'
fs.cc:4:6: warning: function 'f' exceeds recommended size/complexity thresholds
fs.cc:5:6: warning: function 'g' exceeds recommended size/complexity thresholds
fs.cc:6:6: warning: function 'h' exceeds recommended size/complexity thresholds
fs.cc:7:6: warning: function 'k' exceeds recommended size/complexity thresholds
XEOF
options8_case "memory names" cert-oop57-cpp mc.cc c++17 "cert-oop57-cpp.MemCpyNames: '::my::mc', cert-oop57-cpp.MemSetNames: 'my::ms', cert-oop57-cpp.MemCmpNames: 'cm'" "" "" <<'XEOF'
mc.cc:4:102: warning: calling 'memcpy' on a non-trivially copyable class is undefined
mc.cc:4:134: warning: calling 'memset' on a non-trivially default constructible class is undefined
mc.cc:4:22: warning: calling 'mc' on a non-trivially copyable class is undefined
mc.cc:4:49: warning: calling 'ms' on a non-trivially default constructible class is undefined
XEOF
options8_case "enum strict true" bugprone-suspicious-enum-usage en.cc c++17 "bugprone-suspicious-enum-usage.StrictMode: true" "" "" <<'XEOF'
en.cc:1:1: warning: enum type seems like a bitmask (contains mostly power-of-2 literals) but a literal is not power-of-2
en.cc:1:42: warning: enum type seems like a bitmask (contains mostly power-of-2 literals), but this literal is not a power-of-2
en.cc:2:1: warning: enum type seems like a bitmask (contains mostly power-of-2 literals) but some literals are not power-of-2
en.cc:3:88: warning: enum values are from different enum types
XEOF
options8_case "override instantiations ignored true" modernize-use-override oi.cc c++17 "modernize-use-override.IgnoreTemplateInstantiations: true" "" "" <<'XEOF'
oi.cc:3:39: warning: annotate this function with 'override' or (rarely) 'final'
XEOF
options8_case "narrowing instantiations true" bugprone-narrowing-conversions na.cc c++17 "bugprone-narrowing-conversions.WarnWithinTemplateInstantiation: true" "" "" <<'XEOF'
na.cc:1:41: warning: narrowing conversion from 'double' to 'int'
na.cc:1:41: warning: narrowing conversion from 'long' to signed type 'int' is implementation-defined
na.cc:1:49: warning: narrowing conversion from 'double' to 'int'
na.cc:1:49: warning: narrowing conversion from 'long' to signed type 'int' is implementation-defined
na.cc:2:53: warning: narrowing conversion from 'int' to signed type 'char' is implementation-defined
na.cc:3:83: warning: narrowing conversion from 'double' to 'float'
XEOF
options8_case "enum strict false" bugprone-suspicious-enum-usage en.cc c++17 "bugprone-suspicious-enum-usage.StrictMode: false" "" "" <<'XEOF'
en.cc:3:88: warning: enum values are from different enum types
XEOF
options8_case "override instantiations ignored false" modernize-use-override oi.cc c++17 "modernize-use-override.IgnoreTemplateInstantiations: false" "" "" <<'XEOF'
oi.cc:2:39: warning: annotate this function with 'override' or (rarely) 'final'
oi.cc:2:44: warning: annotate this function with 'override' or (rarely) 'final'
oi.cc:3:39: warning: annotate this function with 'override' or (rarely) 'final'
oi.cc:3:49: warning: annotate this function with 'override' or (rarely) 'final'
XEOF
options8_case "narrowing instantiations false" bugprone-narrowing-conversions na.cc c++17 "bugprone-narrowing-conversions.WarnWithinTemplateInstantiation: false" "" "" <<'XEOF'

XEOF
options8_case "container default" cppcoreguidelines-pro-bounds-avoid-unchecked-container-access pc.cc c++23 "" "" "1" <<'XEOF'
pc.cc:5:19: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:30: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:43: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:4: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:52: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:7: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:86: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:98: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
--- fixed
#include <vector>
#include <map>
namespace my { struct V { int& operator[](int); }; struct W { int at(int); int& operator[](int); }; struct M { int operator[](); int operator[](int, int); }; }
void f(std::vector<std::vector<int>>& v, my::V a, my::W w, std::vector<int>* p, std::map<int,int> mm, my::M m, int i) {
  v[i][i+1] = 0; a[0] += 1; w[i] = 2; (*p)[i] = 3; p->operator[](i) = 4; mm[i] = 5; m[]; m[1,2]; v.operator[](i).clear();
}
XEOF
options8_case "container at" cppcoreguidelines-pro-bounds-avoid-unchecked-container-access pc.cc c++23 "cppcoreguidelines-pro-bounds-avoid-unchecked-container-access.FixMode: at" "" "1" <<'XEOF'
pc.cc:5:19: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:30: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:43: warning: possibly unsafe 'operator[]', consider bounds-safe alternative 'at()'
pc.cc:5:4: warning: possibly unsafe 'operator[]', consider bounds-safe alternative 'at()'
pc.cc:5:52: warning: possibly unsafe 'operator[]', consider bounds-safe alternative 'at()'
pc.cc:5:7: warning: possibly unsafe 'operator[]', consider bounds-safe alternative 'at()'
pc.cc:5:86: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:98: warning: possibly unsafe 'operator[]', consider bounds-safe alternative 'at()'
--- fixed
#include <vector>
#include <map>
namespace my { struct V { int& operator[](int); }; struct W { int at(int); int& operator[](int); }; struct M { int operator[](); int operator[](int, int); }; }
void f(std::vector<std::vector<int>>& v, my::V a, my::W w, std::vector<int>* p, std::map<int,int> mm, my::M m, int i) {
  v.at(i).at(i+1) = 0; a[0] += 1; w[i] = 2; (*p).at(i) = 3; p->at(i) = 4; mm[i] = 5; m[]; m[1,2]; v.at(i).clear();
}
XEOF
options8_case "container function" cppcoreguidelines-pro-bounds-avoid-unchecked-container-access pc.cc c++23 "cppcoreguidelines-pro-bounds-avoid-unchecked-container-access.FixMode: function, cppcoreguidelines-pro-bounds-avoid-unchecked-container-access.FixFunction: 'x::y', cppcoreguidelines-pro-bounds-avoid-unchecked-container-access.FixFunctionEmptyArgs: 'e::f'" "" "1" <<'XEOF'
pc.cc:5:19: warning: possibly unsafe 'operator[]', use safe function 'x::y()' instead
pc.cc:5:30: warning: possibly unsafe 'operator[]', use safe function 'x::y()' instead
pc.cc:5:43: warning: possibly unsafe 'operator[]', use safe function 'x::y()' instead
pc.cc:5:4: warning: possibly unsafe 'operator[]', use safe function 'x::y()' instead
pc.cc:5:52: warning: possibly unsafe 'operator[]', use safe function 'x::y()' instead
pc.cc:5:7: warning: possibly unsafe 'operator[]', use safe function 'x::y()' instead
pc.cc:5:86: warning: possibly unsafe 'operator[]', use safe function 'e::f() instead
pc.cc:5:98: warning: possibly unsafe 'operator[]', use safe function 'x::y()' instead
--- fixed
#include <vector>
#include <map>
namespace my { struct V { int& operator[](int); }; struct W { int at(int); int& operator[](int); }; struct M { int operator[](); int operator[](int, int); }; }
void f(std::vector<std::vector<int>>& v, my::V a, my::W w, std::vector<int>* p, std::map<int,int> mm, my::M m, int i) {
  x::y(x::y(v, i), i+1) = 0; x::y(a, 0) += 1; x::y(w, i) = 2; x::y((*p), i) = 3; x::y(*p, i) = 4; mm[i] = 5; e::f(m); m[1,2]; x::y(v, i).clear();
}
XEOF
options8_case "container excluded" cppcoreguidelines-pro-bounds-avoid-unchecked-container-access pc.cc c++23 "cppcoreguidelines-pro-bounds-avoid-unchecked-container-access.ExcludeClasses: 'my::V'" "" "1" <<'XEOF'
pc.cc:5:30: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:43: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:4: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:52: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:76: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:7: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:86: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
pc.cc:5:98: warning: possibly unsafe 'operator[]', consider bounds-safe alternatives
--- fixed
#include <vector>
#include <map>
namespace my { struct V { int& operator[](int); }; struct W { int at(int); int& operator[](int); }; struct M { int operator[](); int operator[](int, int); }; }
void f(std::vector<std::vector<int>>& v, my::V a, my::W w, std::vector<int>* p, std::map<int,int> mm, my::M m, int i) {
  v[i][i+1] = 0; a[0] += 1; w[i] = 2; (*p)[i] = 3; p->operator[](i) = 4; mm[i] = 5; m[]; m[1,2]; v.operator[](i).clear();
}
XEOF
options8_case "simd c++17" portability-simd-intrinsics si.cc c++17 "portability-simd-intrinsics.Suggest: true" "-msse4.1" "" <<'XEOF'
si.cc:2:155: warning: '_mm_max_ps' can be replaced by std::experimental::simd::max
si.cc:2:172: warning: '_mm_min_ps' can be replaced by std::experimental::simd::min
si.cc:2:189: warning: '_mm_add_epi32' can be replaced by operator+ on std::experimental::simd objects
si.cc:2:247: warning: '_mm_add_ss' can be replaced by operator+ on std::experimental::simd objects
si.cc:2:51: warning: '_mm_add_ps' can be replaced by operator+ on std::experimental::simd objects
si.cc:2:69: warning: '_mm_sub_ps' can be replaced by operator- on std::experimental::simd objects
si.cc:2:86: warning: '_mm_mul_ps' can be replaced by operator* on std::experimental::simd objects
XEOF
options8_case "simd c++20" portability-simd-intrinsics si.cc c++20 "portability-simd-intrinsics.Suggest: true" "-msse4.1" "" <<'XEOF'
si.cc:2:155: warning: '_mm_max_ps' can be replaced by std::simd::max
si.cc:2:172: warning: '_mm_min_ps' can be replaced by std::simd::min
si.cc:2:189: warning: '_mm_add_epi32' can be replaced by operator+ on std::simd objects
si.cc:2:247: warning: '_mm_add_ss' can be replaced by operator+ on std::simd objects
si.cc:2:51: warning: '_mm_add_ps' can be replaced by operator+ on std::simd objects
si.cc:2:69: warning: '_mm_sub_ps' can be replaced by operator- on std::simd objects
si.cc:2:86: warning: '_mm_mul_ps' can be replaced by operator* on std::simd objects
XEOF
options8_case "simd Std" portability-simd-intrinsics si.cc c++20 "portability-simd-intrinsics.Suggest: true, portability-simd-intrinsics.Std: 'x::y'" "-msse4.1" "" <<'XEOF'
si.cc:2:155: warning: '_mm_max_ps' can be replaced by x::y::simd::max
si.cc:2:172: warning: '_mm_min_ps' can be replaced by x::y::simd::min
si.cc:2:189: warning: '_mm_add_epi32' can be replaced by operator+ on x::y::simd objects
si.cc:2:247: warning: '_mm_add_ss' can be replaced by operator+ on x::y::simd objects
si.cc:2:51: warning: '_mm_add_ps' can be replaced by operator+ on x::y::simd objects
si.cc:2:69: warning: '_mm_sub_ps' can be replaced by operator- on x::y::simd objects
si.cc:2:86: warning: '_mm_mul_ps' can be replaced by operator* on x::y::simd objects
XEOF
options8_case "designated POD" modernize-use-designated-initializers md.cc c++20 "modernize-use-designated-initializers.RestrictToPODTypes: true" "" "" <<'XEOF'
md.cc:3:15: warning: use designated initializer list to initialize 'P'
md.cc:3:37: warning: use designated initializer list to initialize 'R'
md.cc:3:38: warning: use designated initializer list to initialize 'P'
XEOF
options8_case "designated c++17" modernize-use-designated-initializers md.cc c++17 "modernize-use-designated-initializers.StrictCppStandardCompliance: false" "" "" <<'XEOF'
md.cc:3:15: warning: use designated initializer list to initialize 'P'
md.cc:3:25: warning: use designated initializer list to initialize 'Q'
md.cc:3:37: warning: use designated initializer list to initialize 'R'
md.cc:3:38: warning: use designated initializer list to initialize 'P'
md.cc:3:51: warning: use designated initializer list to initialize 'E'
md.cc:3:52: warning: use designated initializer list to initialize 'D'
XEOF
options8_case "header includes true" modernize-deprecated-headers dm.cc c++17 "modernize-deprecated-headers.CheckHeaderFile: true" "" "" <<'XEOF'
dd.h:1:10: warning: inclusion of deprecated C++ header 'assert.h'; consider using 'cassert' instead
dd.h:2:10: warning: inclusion of deprecated C++ header 'stdio.h'; consider using 'cstdio' instead
dm.cc:1:10: warning: inclusion of deprecated C++ header 'stdlib.h'; consider using 'cstdlib' instead
XEOF
options8_case "header includes false" modernize-deprecated-headers dm.cc c++17 "modernize-deprecated-headers.CheckHeaderFile: false" "" "" <<'XEOF'
dm.cc:1:10: warning: inclusion of deprecated C++ header 'stdlib.h'; consider using 'cstdlib' instead
XEOF
