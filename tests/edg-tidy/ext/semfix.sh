#!/usr/bin/env bash
# Semantic checks against clang-tidy 23. Sourced by run.sh.
echo "=== semantic checks agree with clang-tidy ==="

cat > "$TMP/semfix.cpp" <<'CPP'
#include <cstdlib>
#include <string>
#include <vector>
void use(int);
int get();
void rec_direct(int depth) { if (depth) rec_direct(depth - 1); }
void rec_b(int depth);
void rec_a(int depth) { rec_b(depth); }
void rec_b(int depth) { rec_a(depth); }
void rec_lambda() { auto again = [](auto self) -> void {}; again(again); }
void real_pair(int width, int depth) { use(width); use(depth); }
void together(int left, int right) { use(left + right); }
void loops(int count, bool flag) {
  int idx = 0, other = 0;
  while (idx < 10) { use(other); }
  while (idx < count) { other++; }
  while (idx < 10) { idx++; }
  while (flag) {}
  while (idx < get()) {}
  while (idx < 10) { if (other) std::exit(1); }
  for (int k = 0; k < 10; ++other) {}
  for (int q = 0; q < 2; ++q) {}
}
struct Src { const std::string &name() const; };
void copies(const Src &src, std::vector<std::string> &all) {
  std::string copy = src.name(); use(copy.size());
  std::string changed = src.name(); changed += "x";
  for (std::string each : all) { use(each.size()); }
  all.clear();
  for (std::string mut : all) { mut += "x"; }
  int untouched = 1; use(untouched);
  auto run = [&] { int inner = 2; use(inner); };
  run();
}
struct Base { virtual ~Base() {} virtual void draw(int width) {} };
struct Derived : Base { void draw(int width) override {} };
struct Holder {
  int shown;
  int read() const { return shown; }
  int *handle() { return &shown; }
};
namespace {
struct Quiet { int twice(int num) const { return num * 2; } };
}
enum Colour { Red, Green };
void widths(signed char tiny, unsigned char small, bool *flag) {
  if (tiny == small) {}
  if (flag) {}
  if (flag) { *flag = true; }
}
CPP
semfix_checks='-*,misc-no-recursion,bugprone-easily-swappable-parameters,misc-const-correctness,modernize-use-nodiscard,misc-non-private-member-variables-in-classes,performance-enum-size,bugprone-infinite-loop,performance-unnecessary-copy-initialization,misc-unused-parameters,cppcoreguidelines-virtual-class-destructor,modernize-use-integer-sign-comparison,bugprone-bool-pointer-implicit-conversion,readability-make-member-function-const,performance-for-range-copy'
# The expected lines are clang-tidy's output, so the two sets must be equal.
semfix_want="$(cat <<'WANT'
semfix.cpp:10:34)' can be declared 'const' [misc-const-correctness]
semfix.cpp:15:3: warning: this loop is infinite; none of its condition variables (idx) are updated in the loop body [bugprone-infinite-loop]
semfix.cpp:16:3: warning: this loop is infinite; none of its condition variables (idx, count) are updated in the loop body [bugprone-infinite-loop]
semfix.cpp:18:3: warning: this loop is infinite; none of its condition variables (flag) are updated in the loop body [bugprone-infinite-loop]
semfix.cpp:21:3: warning: this loop is infinite; none of its condition variables (k) are updated in the loop body [bugprone-infinite-loop]
semfix.cpp:21:8: warning: variable 'k' of type 'int' can be declared 'const' [misc-const-correctness]
semfix.cpp:24:14: warning: function 'name' should be marked [[nodiscard]] [modernize-use-nodiscard]
semfix.cpp:26:15: warning: the variable 'copy' of type 'std::string' (aka 'basic_string<char>') is copy-constructed from a const reference but is only used as const reference; consider making it a const reference [performance-unnecessary-copy-initialization]
semfix.cpp:26:3: warning: variable 'copy' of type 'std::string' (aka 'basic_string<char>') can be declared 'const' [misc-const-correctness]
semfix.cpp:28:20: warning: loop variable is copied but only used as const reference; consider making it a const reference [performance-for-range-copy]
semfix.cpp:28:8: warning: variable 'each' of type 'std::string' (aka 'basic_string<char>') can be declared 'const' [misc-const-correctness]
semfix.cpp:31:3: warning: variable 'untouched' of type 'int' can be declared 'const' [misc-const-correctness]
semfix.cpp:32:14)' can be declared 'const' [misc-const-correctness]
semfix.cpp:32:20: warning: variable 'inner' of type 'int' can be declared 'const' [misc-const-correctness]
semfix.cpp:38:7: warning: member variable 'shown' has public visibility [misc-non-private-member-variables-in-classes]
semfix.cpp:39:3: warning: function 'read' should be marked [[nodiscard]] [modernize-use-nodiscard]
semfix.cpp:43:16: warning: function 'twice' should be marked [[nodiscard]] [modernize-use-nodiscard]
semfix.cpp:45:6: warning: enum 'Colour' uses a larger base type ('unsigned int', size: 4 bytes) than necessary for its value set, consider using 'std::uint8_t' (1 byte) as the base type to reduce its size [performance-enum-size]
semfix.cpp:48:7: warning: dubious check of 'bool *' against 'nullptr', did you mean to dereference it? [bugprone-bool-pointer-implicit-conversion]
semfix.cpp:6:6: warning: function 'rec_direct' is within a recursive call chain [misc-no-recursion]
semfix.cpp:8:6: warning: function 'rec_a' is within a recursive call chain [misc-no-recursion]
semfix.cpp:9:6: warning: function 'rec_b' is within a recursive call chain [misc-no-recursion]
WANT
)"
semfix_got="$("$BIN" "--checks=$semfix_checks" "$TMP/semfix.cpp" -- -std=c++17 2>/dev/null |
  grep 'warning' | sed -E 's|^.*/||; s/,[a-z0-9.,-]+\]$/]/' | LC_ALL=C sort)"
assert_eq "semantic diagnostics equal clang-tidy's" "$semfix_got" "$semfix_want"

# Once crashed in the front end's trivially-copyable query.
cat > "$TMP/semfix_crash.cpp" <<'CPP'
int get_local_id(int); int get_global_id(int); int get_compute_id(int);
struct S { int f; int g; };
void f(int *a, int n) {
  int tid = get_local_id(0) + 0;
  for (int i = 0; i < tid; i++) {}
  int x = tid + 1;
  while (x) {}
  for (int i = 0; i < n; i++) {}
  int y; y = get_compute_id(0);
  do {} while (y);
  while (get_local_id(0)) {}
  for (int i = 0; i < get_local_id(0) + 1; i++) {}
  int z = x;
  do {} while (z < n);
  struct S s; s.f = get_local_id(1); while (s.f) {}
  struct S t = { get_local_id(0), 0 }; while (t.f) {}
  int w = get_local_id(0); while (w) {}
  int v; v += tid; while (v) {}
}
CPP
"$BIN" '--checks=-*,performance-*,misc-*' "$TMP/semfix_crash.cpp" -- -std=c++17 >/dev/null 2>&1
assert_eq "braced initializer of a plain struct does not crash" "$?" 0

# Scoped enums keep their enumerators elsewhere than unscoped ones.
printf '%s\n' 'enum class Big { X = 1000 };' 'enum class Neg { N = -1, P = 1 };' 'enum class Small { a = 200 };' >"$TMP/semfix_enum.cpp"
semfix_got="$("$BIN" '--checks=-*,performance-enum-size' "$TMP/semfix_enum.cpp" -- -std=c++17 2>/dev/null |
  grep -o ':[0-9]*:[0-9]*: warning: enum [^ ]* uses\|std::u\?int[0-9]*_t' | tr '\n' ' ')"
assert_eq "scoped enum size" "$semfix_got" \
  ":1:12: warning: enum 'Big' uses std::uint16_t :2:12: warning: enum 'Neg' uses std::int8_t :3:12: warning: enum 'Small' uses std::uint8_t "
