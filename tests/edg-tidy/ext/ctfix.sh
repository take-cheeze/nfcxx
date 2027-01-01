#!/usr/bin/env bash
# `--fix` writes what clang-tidy 23's writes. Sourced by run.sh; each expected
# file is clang-tidy's output for the same input.
echo "=== fixes agree with clang-tidy ==="

ctfix="$TMP/ctfix"
mkdir -p "$ctfix"
cat > "$ctfix/member.cpp" <<'CPP'
#include "member.hpp"
int *Box::data() const { return data_; }
int Box::twice(int n) { return n * 2; }
CPP
cat > "$ctfix/member.hpp" <<'CPP'
#pragma once
struct Box {
  int size_;
  int *data_;
  int *data() const;
  static int twice(int n);
};
CPP
"$BIN" --semantic --fix --checks='-*,readability-make-member-function-const,readability-convert-member-functions-to-static' "$ctfix/member.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix member header" "$(cat "$ctfix/member.hpp")" "$(cat <<'CPP'
#pragma once
struct Box {
  int size_;
  int *data_;
  int *data() const;
  static int twice(int n);
};
CPP
)"
cat > "$ctfix/std_static.cpp" <<'CPP'
#include <string>
#include <string_view>
struct S { static constexpr int k = 3; };
bool f(const std::string &a, std::string_view b, S s) {
  return a.find(' ') != a.npos && b.find('x') == b.npos && s.k > 0;
}
CPP
"$BIN" --semantic --fix --checks='-*,readability-static-accessed-through-instance' "$ctfix/std_static.cpp" -- -std=c++17 > /dev/null 2>&1 || true
cat > "$ctfix/pmi.cpp" <<'CPP'
struct A {
  int first;
  int second;
  int third;
  bool last;
  A(int v) : second(v), last(false) {
    first = v;
    third = v + 1;
    last = v > 0;
  }
  A() {
    first = 1;
    second = 2;
  }
};
CPP
"$BIN" --semantic --fix --checks='-*,cppcoreguidelines-prefer-member-initializer' "$ctfix/pmi.cpp" -- -std=c++17 > /dev/null 2>&1 || true
cat > "$ctfix/minmax.cpp" <<'CPP'
#include <algorithm>
#include <cstdint>
int f(int a, int b, int c) { return std::max(a, std::max(b, c)); }
int g(int a, int b, int c, int d) { return std::min(std::min(a, b), std::min(c, d)); }
unsigned long h(unsigned long a, unsigned long b) { return std::max<std::uint64_t>(a, std::max<uint64_t>(b, 1)); }
int i(int a, char b, int c) { return std::max<int>(a, std::max<int>(b, c)); }
CPP
"$BIN" --semantic --fix --checks='-*,modernize-min-max-use-initializer-list' "$ctfix/minmax.cpp" -- -std=c++17 > /dev/null 2>&1 || true
cat > "$ctfix/params.cpp" <<'CPP'
namespace {
int first(int unused, int kept) { return kept; }
int last(int kept, int unused) { return kept; }
int taken(int unused) { return 1; }
}
int (*address)(int) = taken;
int exported(int unused) { return 2; }
int run() { return first(1, 2) + last(3, 4); }
CPP
"$BIN" --semantic --fix --checks='-*,misc-unused-parameters' "$ctfix/params.cpp" -- -std=c++17 > /dev/null 2>&1 || true
cat > "$ctfix/loops.cpp" <<'CPP'
#include <cstddef>
#include <string>
#include <vector>
struct R { int a; std::string s; };
void use(int);
void usec(const R &);
void mut(R &);
int arr[10];
void f(std::vector<int> &values, std::vector<R> &recs, const std::vector<R> &crecs, std::string &s) {
  for (std::size_t i = 0; i < values.size(); ++i) use(values[i]);
  for (std::size_t i = 0; i < values.size(); ++i) values[i] = 1;
  for (std::size_t i = 0; i < recs.size(); ++i) usec(recs[i]);
  for (std::size_t i = 0; i < recs.size(); ++i) mut(recs[i]);
  for (std::size_t i = 0; i < crecs.size(); ++i) { use(crecs[i].a); }
  for (std::size_t i = 0; i < s.size(); ++i) use(s[i]);
  for (int i = 0; i < 10; ++i) use(arr[i]);
  for (std::size_t i = 0; i < values.size(); ++i) { int x = values[i]; use(x); }
  for (std::size_t i = 0; i < recs.size(); ++i) { const auto &r = recs[i]; use(r.a); }
}
CPP
"$BIN" --semantic --fix --checks='-*,modernize-loop-convert' "$ctfix/loops.cpp" -- -std=c++17 > /dev/null 2>&1 || true
cat > "$ctfix/boolfix.cpp" <<'CPP'
int f(int a, int *p, bool b, unsigned u) {
  bool x;
  x = !a;
  x = p;
  b &= !a;
  if (!(unsigned)a) x = (unsigned)a;
  b = a ? !u : !p;
  if (::f && p) x = true;
  return a + x;
}
CPP
"$BIN" --semantic --fix --checks='-*,readability-implicit-bool-conversion' "$ctfix/boolfix.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix member" "$(cat "$ctfix/member.cpp")" "$(cat <<'CPP'
#include "member.hpp"
int *Box::data() const { return data_; }
int Box::twice(int n) { return n * 2; }
CPP
)"
assert_eq "ct fix std_static" "$(cat "$ctfix/std_static.cpp")" "$(cat <<'CPP'
#include <string>
#include <string_view>
struct S { static constexpr int k = 3; };
bool f(const std::string &a, std::string_view b, S s) {
  return a.find(' ') != std::string::npos && b.find('x') == std::string_view::npos && S::k > 0;
}
CPP
)"
assert_eq "ct fix pmi" "$(cat "$ctfix/pmi.cpp")" "$(cat <<'CPP'
struct A {
  int first;
  int second;
  int third;
  bool last;
  A(int v) : first(v), second(v), third(v + 1), last(v > 0) {
    
    
    
  }
  A() : first(1), second(2) {
    
    
  }
};
CPP
)"
assert_eq "ct fix minmax" "$(cat "$ctfix/minmax.cpp")" "$(cat <<'CPP'
#include <algorithm>
#include <cstdint>
int f(int a, int b, int c) { return std::max({a, b, c}); }
int g(int a, int b, int c, int d) { return std::min({a, b, c, d}); }
unsigned long h(unsigned long a, unsigned long b) { return std::max<std::uint64_t>({a, b, static_cast<unsigned long>(1)}); }
int i(int a, char b, int c) { return std::max<int>({a, static_cast<int>(b), c}); }
CPP
)"
assert_eq "ct fix params" "$(cat "$ctfix/params.cpp")" "$(cat <<'CPP'
namespace {
int first(int kept) { return kept; }
int last(int kept) { return kept; }
int taken(int  /*unused*/) { return 1; }
}
int (*address)(int) = taken;
int exported(int  /*unused*/) { return 2; }
int run() { return first(2) + last(3); }
CPP
)"
assert_eq "ct fix loops" "$(cat "$ctfix/loops.cpp")" "$(cat <<'CPP'
#include <cstddef>
#include <string>
#include <vector>
struct R { int a; std::string s; };
void use(int);
void usec(const R &);
void mut(R &);
int arr[10];
void f(std::vector<int> &values, std::vector<R> &recs, const std::vector<R> &crecs, std::string &s) {
  for (int value : values) use(value);
  for (int & value : values) value = 1;
  for (const auto & rec : recs) usec(rec);
  for (auto & rec : recs) mut(rec);
  for (const auto & crec : crecs) { use(crec.a); }
  for (char i : s) use(i);
  for (int i : arr) use(i);
  for (int x : values) { use(x); }
  for (const auto & r : recs) { use(r.a); }
}
CPP
)"
assert_eq "ct fix boolfix" "$(cat "$ctfix/boolfix.cpp")" "$(cat <<'CPP'
int f(int a, int *p, bool b, unsigned u) {
  bool x;
  x = (a == 0);
  x = (p != nullptr);
  b &= a == 0;
  if (((unsigned)a) == 0u) x = (((unsigned)a) != 0u);
  b = (a != 0) ? (u == 0u) : (p == nullptr);
  if ((::f != nullptr) && (p != nullptr)) x = true;
  return a + static_cast<int>(x);
}
CPP
)"

# A function of namespace std is declared by a system header too: no fix.
cat > "$ctfix/stdfn.cpp" <<'CPP'
#include <string>
namespace std {
void shown(string p) { (void)p.size(); }
}
CPP
cp "$ctfix/stdfn.cpp" "$ctfix/stdfn.orig"
out=$("$BIN" --semantic --fix --checks='-*,performance-unnecessary-value-param' "$ctfix/stdfn.cpp" -- -std=c++17 2>&1 || true)
assert_eq "ct value-param in std reported" "$(grep -c "stdfn.cpp:3:.*performance-unnecessary-value-param" <<<"$out")" "1"
assert_eq "ct value-param in std unfixed" "$(cat "$ctfix/stdfn.cpp")" "$(cat "$ctfix/stdfn.orig")"

# Constructors taking by value, copies bound by reference, lambdas' types.
cat > "$ctfix/pbv.cpp" <<'CPP'
#include <string>
struct B {
  std::string a, b;
  B(const std::string &x, const std::string &y);
  B(std::string z) : a(z) {}
};
B::B(const std::string &x, const std::string &y) : a(x), b(y) {}
CPP
"$BIN" --semantic --fix --checks='-*,modernize-pass-by-value' "$ctfix/pbv.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix pass-by-value" "$(cat "$ctfix/pbv.cpp")" "$(cat <<'CPP'
#include <string>
#include <utility>
struct B {
  std::string a, b;
  B(std::string x, std::string y);
  B(std::string z) : a(std::move(z)) {}
};
B::B(std::string x, std::string y) : a(std::move(x)), b(std::move(y)) {}
CPP
)"
cat > "$ctfix/copies.cpp" <<'CPP'
#include <string>
struct S { std::string n; const std::string &get() const { return n; } };
std::size_t f(const S &s) {
  std::string a = s.get();
  auto c = s.get();
  if (std::string g = s.get(); !g.empty()) return 1;
  return a.size() + c.size();
}
CPP
"$BIN" --semantic --fix --checks='-*,performance-unnecessary-copy-initialization' "$ctfix/copies.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix copy-initialization" "$(cat "$ctfix/copies.cpp")" "$(cat <<'CPP'
#include <string>
struct S { std::string n; const std::string &get() const { return n; } };
std::size_t f(const S &s) {
  const std::string& a = s.get();
  const auto& c = s.get();
  if (const std::string& g = s.get(); !g.empty()) return 1;
  return a.size() + c.size();
}
CPP
)"
cat > "$ctfix/lambdas.cpp" <<'CPP'
void use(int);
namespace {
struct Form { int a; };
}
void f() {
  int s = 0;
  auto a = [&](auto f) { s += f(1); };
  auto c = [](auto... args) { (use(args), ...); };
  auto d = [&](Form x) { return x; };
  a([](int v) { return v; });
  c(1); d(Form{1});
}
CPP
"$BIN" --semantic --fix --checks='-*,modernize-use-trailing-return-type' "$ctfix/lambdas.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix lambdas" "$(sed -n '7,10p' "$ctfix/lambdas.cpp")" "$(cat <<'CPP'
  auto a = [&](auto f) -> auto { s += f(1); };
  auto c = [](auto... args) -> auto { (use(args), ...); };
  auto d = [&](Form x) -> Form { return x; };
  a([](int v) -> int { return v; });
CPP
)"
cat > "$ctfix/clamp.cpp" <<'CPP'
#include <cstddef>
std::size_t clamp(std::size_t len) {
  const std::size_t limit = 45;
  if (len > limit) len = limit;
  return len;
}
CPP
"$BIN" --semantic --fix --checks='-*,readability-use-std-min-max' "$ctfix/clamp.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix min of a named constant" "$(cat "$ctfix/clamp.cpp")" "$(cat <<'CPP'
#include <algorithm>
#include <cstddef>
std::size_t clamp(std::size_t len) {
  const std::size_t limit = 45;
  len = std::min(len, limit);
  return len;
}
CPP
)"
cat > "$ctfix/mathh.c" <<'CPP'
#include <algorithm>
void use(double);
void f() {
  double d;
  use(d = 1);
}
#ifdef __unix__
#include <unistd.h>
#endif
CPP
cp "$ctfix/mathh.c" "$ctfix/mathh.cpp"
"$BIN" --semantic --fix --checks='-*,cppcoreguidelines-init-variables' "$ctfix/mathh.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix include behind a condition" "$(cat "$ctfix/mathh.cpp")" "$(cat <<'CPP'
#include <algorithm>
void use(double);
void f() {
  double d = NAN;
  use(d = 1);
}
#ifdef __unix__
#include <math.h>
#include <unistd.h>
#endif
CPP
)"

cat > "$ctfix/constfix.cpp" <<'CPP'
#include <chrono>
#include <utility>
#include <vector>
struct T { int a; T *next; };
T *as(int);
void use(double);
void f(int b) {
  for (T *p = as(b); p; p = p->next)
    use(p->a);
  double now = std::chrono::duration<double, std::milli>(1).count();
  use(now);
  std::vector<std::pair<int, int>> v(b);
  use(v.size());
}
void *g(long p) { return reinterpret_cast<void *>(p); }
CPP
"$BIN" --semantic --fix --checks='-*,misc-const-correctness' "$ctfix/constfix.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix const-correctness" "$(cat "$ctfix/constfix.cpp")" "$(cat <<'CPP'
#include <chrono>
#include <utility>
#include <vector>
struct T { int a; T *next; };
T *as(int);
void use(double);
void f(int b) {
  for (T  const*p = as(b); p; p = p->next)
    use(p->a);
  double const now = std::chrono::duration<double, std::milli>(1).count();
  use(now);
  std::vector<std::pair<int, int>> const v(b);
  use(v.size());
}
void *g(long p) { return reinterpret_cast<void *>(p); }
CPP
)"
