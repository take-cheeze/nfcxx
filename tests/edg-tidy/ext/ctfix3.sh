# More fix-its as clang-tidy 23 writes them.  Sourced by run.sh; each expected
# file is clang-tidy's output for the same input.
echo "=== more fixes agree with clang-tidy ==="

ctfix3="$TMP/ctfix3"
mkdir -p "$ctfix3/inc"

cat > "$ctfix3/bools.cpp" <<'CPP'
bool f1(int a) { if (a == 0) return false; return true; }
bool f2(int a) { if (a < 0) return true; else return false; }
bool f4(int *p) { if (p) return true; return false; }
bool f6(int a) { bool r; if (a > 1) r = true; else r = false; return r; }
int f9(int b) { if (b) return false; return true; }
bool f10(int a) {
  if (a > 3) {
    return true;
  } else {
    return false;
  }
}
bool f11(int a) {
  if (a & 1)
    return true;
  return false; // c
}
bool g1(bool x, bool y) { return x && y && false; }
bool g2(bool x, bool y) { return x && !y && true; }
void g3(bool only, int i, const char *p) {
  if (!(only && !(i >= 0 && i <= 9))) return;
  if (!((only ? p[0] == 'a' : p[0] == 'b') && i == 4)) return;
}
CPP
"$BIN" --semantic --fix --checks='-*,readability-simplify-boolean-expr' "$ctfix3/bools.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix literal returns and De Morgan" "$(cat "$ctfix3/bools.cpp")" "$(cat <<'CPP'
bool f1(int a) { return a != 0; }
bool f2(int a) { return a < 0; }
bool f4(int *p) { return p != nullptr; }
bool f6(int a) { bool r; r = a > 1; return r; }
int f9(int b) { return b == 0; }
bool f10(int a) {
  return a > 3;
}
bool f11(int a) {
  return (a & 1) != 0; // c
}
bool g1(bool x, bool y) { return false; }
bool g2(bool x, bool y) { return x && !y; }
void g3(bool only, int i, const char *p) {
  if (!only || (i >= 0 && i <= 9)) return;
  if (!(only ? p[0] == 'a' : p[0] == 'b') || i != 4) return;
}
CPP
)"
cat > "$ctfix3/lambdas.cpp" <<'CPP'
#include <cstddef>
#include <cstdint>
void g(std::size_t o, std::uint64_t u) {
  auto f2 = [](uint32_t x, uint32_t y) { return y ? x / y : (x = 1, 0u); };
  auto f3 = [](uint32_t x) { return x + 1; };
  auto f4 = [](uint32_t x) { return x + 1u; };
  auto f5 = [](int64_t x) { int64_t r = 0; while (r < x) r = r * 2 + 1; return r; };
  auto f6 = [](std::size_t q, bool i) { return i ? q : q + 1; };
  auto f7 = [](std::size_t q) { return q + sizeof(int) * 2; };
  auto outer = [](auto &self, int n) {
    auto plus = [&](int64_t a, int k) { a += k; return a; };
    auto visit = [&](int s) { n += s; };
    visit(static_cast<int>(plus(n, 1)));
    plus(0, 1);
  };
  outer(outer, 1);
}
int64_t ff(int64_t day, int s, int64_t k) { return day * k + s * 60 - (s > 59); }
CPP
"$BIN" --semantic --fix --checks='-*,modernize-use-trailing-return-type,readability-implicit-bool-conversion' "$ctfix3/lambdas.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix deduced lambda types" "$(cat "$ctfix3/lambdas.cpp")" "$(cat <<'CPP'
#include <cstddef>
#include <cstdint>
void g(std::size_t o, std::uint64_t u) {
  auto f2 = [](uint32_t x, uint32_t y) -> unsigned int { return y ? x / y : (x = 1, 0u); };
  auto f3 = [](uint32_t x) -> uint32_t { return x + 1; };
  auto f4 = [](uint32_t x) -> unsigned int { return x + 1u; };
  auto f5 = [](int64_t x) -> int64_t { int64_t r = 0; while (r < x) r = r * 2 + 1; return r; };
  auto f6 = [](std::size_t q, bool i) -> std::size_t { return i ? q : q + 1; };
  auto f7 = [](std::size_t q) -> unsigned long { return q + sizeof(int) * 2; };
  auto outer = [](auto &self, int n) -> auto {
    auto plus = [&](int64_t a, int k) -> int64_t { a += k; return a; };
    auto visit = [&](int s) -> void { n += s; };
    visit(static_cast<int>(plus(n, 1)));
    plus(0, 1);
  };
  outer(outer, 1);
}
auto ff(int64_t day, int s, int64_t k) -> int64_t { return day * k + s * 60 - static_cast<int64_t>(s > 59); }
CPP
)"
cat > "$ctfix3/misc.cpp" <<'CPP'
#include <utility>
#include <cstdlib>
namespace ns { namespace detail { struct Var {}; } }
using Var = ns::detail::Var;
void use(int);
void g(std::pair<int, int> (&at)[2], const char *const (&names)[2]) {
  for (auto &[k, p] : at) use(k + p);
  for (auto &e : at) use(e.first);
  if (const char *e = std::getenv("A")) if (*e) use(1);
  for (const char *n : names)
    if (n)
      try {
        use(*n);
      } catch (const int &) {
      }
}
CPP
"$BIN" --semantic --fix --checks='-*,readability-redundant-qualified-alias,readability-qualified-auto,readability-redundant-nested-if,readability-braces-around-statements' "$ctfix3/misc.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix aliases, nested ifs and braces" "$(cat "$ctfix3/misc.cpp")" "$(cat <<'CPP'
#include <utility>
#include <cstdlib>
namespace ns { namespace detail { struct Var {}; } }
using ns::detail::Var;
void use(int);
void g(std::pair<int, int> (&at)[2], const char *const (&names)[2]) {
  for (auto &[k, p] : at) { use(k + p);
}
  for (auto &e : at) { use(e.first);
}
  if (const char *e = std::getenv("A"); e && (*e)) { use(1);
}
  for (const char *n : names) {
    if (n) {
      try {
        use(*n);
      } catch (const int &) {
      }
}
}
}
CPP
)"
cat > "$ctfix3/inc/two.h" <<'CPP'
#pragma once
void reset(int);
CPP
cat > "$ctfix3/inc/mid.h" <<'CPP'
#pragma once
#include "two.h"
CPP
cat > "$ctfix3/inc/zed.h" <<'CPP'
#pragma once
struct Other {};
CPP
cat > "$ctfix3/inc/main.cpp" <<'CPP'
#include "mid.h"
#if 1
#include "zed.h"
#endif
Other other;
void g() { reset(1); }
CPP
"$BIN" --semantic --fix --checks='-*,misc-include-cleaner' "$ctfix3/inc/main.cpp" -- -std=c++17 > /dev/null 2>&1 || true
assert_eq "ct fix include goes above the first other directive" "$(cat "$ctfix3/inc/main.cpp")" "$(cat <<'CPP'
#include "two.h"
#if 1
#include "zed.h"
#endif
Other other;
void g() { reset(1); }
CPP
)"
