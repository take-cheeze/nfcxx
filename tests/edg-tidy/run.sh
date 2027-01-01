#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${EDG_TIDY_BIN:-$ROOT/build/edg-tidy/edg-tidy}"

if [ ! -x "$BIN" ]; then
  echo "FAIL: $BIN not found (run scripts/setup-edg-tidy.sh && make -C tools/edg-tidy)" >&2
  exit 1
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

PASS=0
FAIL=0

assert_contains() {
  local label="$1" haystack="$2" needle="$3"
  # No pipe: grep -q exits at the first match, and under pipefail the writer's
  # SIGPIPE would turn that match into a failure.
  if grep -Fq -- "$needle" <<<"$haystack"; then
    PASS=$((PASS + 1))
  else
    echo "FAIL [$label]: expected to contain: $needle" >&2
    echo "  actual output:" >&2
    printf '%s\n' "$haystack" | sed 's/^/    /' >&2
    FAIL=$((FAIL + 1))
  fi
}

assert_not_contains() {
  local label="$1" haystack="$2" needle="$3"
  if grep -Fq -- "$needle" <<<"$haystack"; then
    echo "FAIL [$label]: expected NOT to contain: $needle" >&2
    echo "  actual output:" >&2
    printf '%s\n' "$haystack" | sed 's/^/    /' >&2
    FAIL=$((FAIL + 1))
  else
    PASS=$((PASS + 1))
  fi
}

assert_eq() {
  local label="$1" actual="$2" expected="$3"
  if [ "$actual" = "$expected" ]; then
    PASS=$((PASS + 1))
  else
    echo "FAIL [$label]: expected '$expected', got '$actual'" >&2
    FAIL=$((FAIL + 1))
  fi
}

echo "=== 1. --list-checks ==="
out="$("$BIN" --list-checks)"
for chk in \
  readability-braces-around-statements \
  bugprone-suspicious-semicolon \
  bugprone-macro-parentheses \
  bugprone-branch-clone \
  modernize-use-nullptr \
  readability-else-after-return \
  misc-redundant-expression \
  modernize-use-override \
  google-explicit-constructor \
  readability-const-return-type \
  misc-unused-parameters \
  performance-unnecessary-value-param; do
  assert_contains "list-checks $chk" "$out" "$chk"
done

out_filt="$("$BIN" --checks='-*,bugprone-*' --list-checks)"
assert_contains "list-checks filtered has bugprone" "$out_filt" "bugprone-branch-clone"
assert_not_contains "list-checks filtered excludes modernize" "$out_filt" "modernize-use-nullptr"

echo "=== 2. Tier 1 checks ==="
cat > "$TMP/tier1.cc" <<'EOF'
#include <cstddef>

#define BAD_ADD(a, b) a + b
#define GOOD_ADD(a, b) ((a) + (b))

int test_tier1(int x, int y) {
  if (x > 0)
    return 1;

  if (x == 5);
  for (int i = 0; i < 3; ++i);
    while (x < 0);

      do {
    x++;
  } while (0);

  if (x > 10) {
    return 42;
  } else {
    return 42;
  }

  if (x == y) {
    return 7;
  } else {
    return 8;
  }

  int *p = NULL;
  int *q = 0;
  if (q == 0) {
    q = 0;
  }

  bool r1 = (x == x);
  bool r2 = (x != x);
  bool r3 = (x || x);
  bool r4 = (x && x);
  bool ok = (x == y);
  (void)p; (void)r1; (void)r2; (void)r3; (void)r4; (void)ok;
  return 0;
}
EOF

out="$("$BIN" --fast "$TMP/tier1.cc")"
assert_contains "macro-parentheses BAD_ADD" "$out" "tier1.cc:3:"
assert_contains "macro-parentheses check name" "$out" "[bugprone-macro-parentheses]"
assert_not_contains "macro-parentheses GOOD_ADD clean" "$out" "tier1.cc:4:.*bugprone-macro-parentheses"
assert_contains "braces-around-statements" "$out" "tier1.cc:7:"
assert_contains "braces check name" "$out" "[readability-braces-around-statements]"
assert_contains "suspicious-semicolon if" "$out" "tier1.cc:10:"
assert_contains "suspicious-semicolon for" "$out" "tier1.cc:11:"
assert_contains "suspicious-semicolon while" "$out" "tier1.cc:12:"
assert_not_contains "do-while not suspicious" "$out" "tier1.cc:16:"
assert_contains "branch-clone" "$out" "tier1.cc:18:"
assert_contains "branch-clone name" "$out" "[bugprone-branch-clone]"
assert_contains "else-after-return" "$out" "tier1.cc:20:"
assert_contains "else-after-return name" "$out" "[readability-else-after-return]"
assert_contains "use-nullptr NULL" "$out" "tier1.cc:30:"
assert_contains "use-nullptr = 0" "$out" "tier1.cc:31:"
assert_contains "use-nullptr == 0" "$out" "tier1.cc:32:"
assert_contains "redundant ==" "$out" "tier1.cc:36:"
assert_contains "redundant !=" "$out" "tier1.cc:37:"
assert_contains "redundant ||" "$out" "tier1.cc:38:"
assert_contains "redundant &&" "$out" "tier1.cc:39:"
assert_not_contains "non-redundant x==y clean" "$out" "tier1.cc:40:"

echo "=== 3. Tier 1 C mode (no modernize-use-nullptr) ==="
cat > "$TMP/c_mode.c" <<'EOF'
#include <stddef.h>
void f(void) {
  int *p = NULL;
  (void)p;
}
EOF
out="$("$BIN" --fast "$TMP/c_mode.c")"
assert_not_contains "C mode skips modernize-use-nullptr" "$out" "modernize-use-nullptr"

echo "=== 4. Tier 1 --fix (braces + nullptr) ==="
cat > "$TMP/fix1.cc" <<'EOF'
#include <cstddef>
int foo(int x) {
  int *p = NULL;
  int *q = 0;
  if (p == 0)
    return 1;
  if (x > 0) return 2;
  (void)q;
  return 0;
}
EOF
"$BIN" --fast --fix --checks='-*,readability-braces-around-statements,modernize-use-nullptr' "$TMP/fix1.cc" > /dev/null
fixed_text="$(cat "$TMP/fix1.cc")"
assert_contains "fix1 nullptr" "$fixed_text" "int *p = nullptr;"
assert_contains "fix1 0->nullptr" "$fixed_text" "int *q = nullptr;"
assert_contains "fix1 braces" "$fixed_text" "if (p == nullptr) {"
out_after="$("$BIN" --fast --checks='-*,readability-braces-around-statements,modernize-use-nullptr' "$TMP/fix1.cc")"
assert_eq "fix1 clean after fix" "$out_after" ""
g++ -std=c++23 -fsyntax-only "$TMP/fix1.cc"
PASS=$((PASS + 1))

echo "=== 5. NOLINT / NOLINTNEXTLINE ==="
cat > "$TMP/nolint.cc" <<'EOF'
#include <cstddef>
int nolint_test(int x) {
  int *a = NULL; // NOLINT
  int *b = NULL; // NOLINT(modernize-use-nullptr)
  int *c = NULL; // NOLINT(bugprone-branch-clone)
  // NOLINTNEXTLINE
  if (x == x) { return 1; }
  // NOLINTNEXTLINE(misc-redundant-expression)
  if (x != x) { return 2; }
  (void)a; (void)b; (void)c;
  return 0;
}
EOF
out="$("$BIN" --fast "$TMP/nolint.cc")"
assert_not_contains "NOLINT suppresses line 3" "$out" "nolint.cc:3:"
assert_not_contains "NOLINT(check) suppresses line 4" "$out" "nolint.cc:4:"
assert_contains "NOLINT(other) does NOT suppress line 5" "$out" "nolint.cc:5:"
assert_not_contains "NOLINTNEXTLINE suppresses line 7" "$out" "nolint.cc:7:"
assert_not_contains "NOLINTNEXTLINE(check) suppresses line 9" "$out" "nolint.cc:9:"

echo "=== 6. Tier 2 Semantic EDG IL checks + STL headers + --fix ==="
cat > "$TMP/tier2.cc" <<'EOF'
#include <string>
#include <vector>

struct NonTrivial {
  int *data;
  NonTrivial() : data(nullptr) {}
  NonTrivial(const NonTrivial &o) : data(o.data) {}
  ~NonTrivial() {}
};

struct TrivialPod {
  int a;
  int b;
};

struct Base {
  virtual ~Base() = default;
  virtual int compute(int x) const { return x; }
  virtual void reset() {}
  virtual void ping() {}
};

struct Derived : Base {
  int compute(int x) const { return x + 1; }
  void reset() override {}
  void ping() final {}
};

struct Widget {
  Widget(int n) : val(n) {}
  Widget(int a, int b = 0) : val(a + b) {}
  explicit Widget(double d) : val(static_cast<int>(d)) {}
  Widget(const Widget &other) : val(other.val) {}
  Widget(Widget &&other) : val(other.val) {}
  Widget(int a, int b, int c) : val(a + b + c) {}
  int val;
};

const int bad_const_ret() { return 42; }
const int *ok_ptr_to_const(const int *p) { return p; }
int *const bad_const_ptr(int *p) { return p; }
const int &ok_const_ref(const int &r) { return r; }

int unused_param_test(int used, int unused_x, [[maybe_unused]] int ok_unused, int) {
  return used;
}

int value_param_test(NonTrivial nt, const NonTrivial &ok_ref, TrivialPod pod) {
  return (nt.data != nullptr) + (ok_ref.data != nullptr) + pod.a + pod.b;
}

int std_string_param(std::string s) {
  return (int)s.size();
}
EOF

out="$("$BIN" --semantic "$TMP/tier2.cc")"
# modernize-use-override
assert_contains "use-override Derived::compute" "$out" "tier2.cc:24:"
assert_contains "use-override check name" "$out" "[modernize-use-override]"
assert_not_contains "use-override already override clean" "$out" "tier2.cc:25:"
assert_not_contains "use-override already final clean" "$out" "tier2.cc:26:"
# google-explicit-constructor
assert_contains "explicit-ctor Widget(int)" "$out" "tier2.cc:30:"
assert_contains "explicit-ctor Widget(int, int=0)" "$out" "tier2.cc:31:"
assert_contains "explicit-ctor check name" "$out" "[google-explicit-constructor]"
assert_not_contains "explicit-ctor already explicit clean" "$out" "tier2.cc:32:"
assert_not_contains "explicit-ctor copy ctor clean" "$out" "tier2.cc:33:"
out_ec="$("$BIN" --semantic --checks='-*,google-explicit-constructor' "$TMP/tier2.cc")"
assert_not_contains "explicit-ctor move ctor clean" "$out_ec" "tier2.cc:34:"
assert_not_contains "explicit-ctor 3-arg ctor clean" "$out_ec" "tier2.cc:35:"
# readability-const-return-type
assert_contains "const-return-type const int" "$out" "tier2.cc:39:"
assert_not_contains "const-return-type const int* clean" "$out" "tier2.cc:40:"
assert_contains "const-return-type int* const" "$out" "tier2.cc:41:"
assert_not_contains "const-return-type const int& clean" "$out" "tier2.cc:42:.*readability-const-return-type"
# misc-unused-parameters
assert_contains "unused-parameters unused_x" "$out" "parameter 'unused_x' is unused [misc-unused-parameters]"
assert_not_contains "unused-parameters used clean" "$out" "parameter 'used' is unused"
assert_not_contains "unused-parameters maybe_unused clean" "$out" "parameter 'ok_unused' is unused"
# performance-unnecessary-value-param
assert_contains "value-param NonTrivial" "$out" "the parameter 'nt' of type 'NonTrivial' is copied"
assert_contains "value-param std::string" "$out" "the parameter 's' of type 'std::string' (aka"
assert_not_contains "value-param const ref clean" "$out" "the parameter 'ok_ref' is copied"
assert_not_contains "value-param TrivialPod clean" "$out" "the parameter 'pod' is copied"
# system headers skipped!
assert_not_contains "no diagnostics from /usr/include" "$out" "/usr/include"

# Test Tier 2 --fix for modernize-use-override
cp "$TMP/tier2.cc" "$TMP/tier2_fix.cc"
"$BIN" --semantic --fix --checks='-*,modernize-use-override' "$TMP/tier2_fix.cc" > /dev/null
fixed2="$(cat "$TMP/tier2_fix.cc")"
assert_contains "tier2 fix adds override" "$fixed2" "int compute(int x) const override {"
out_after2="$("$BIN" --semantic --checks='-*,modernize-use-override' "$TMP/tier2_fix.cc")"
assert_eq "tier2 override clean after fix" "$out_after2" ""
g++ -std=c++23 -fsyntax-only "$TMP/tier2_fix.cc"
PASS=$((PASS + 1))

echo "=== 7. .clang-tidy config & --warnings-as-errors ==="
mkdir -p "$TMP/proj/sub"
cat > "$TMP/proj/.clang-tidy" <<'EOF'
Checks: '-*,modernize-use-nullptr'
WarningsAsErrors: 'modernize-use-nullptr'
EOF
cat > "$TMP/proj/sub/a.cc" <<'EOF'
#include <cstddef>
void f(int x) {
  if (x) return;
  int *p = NULL;
  (void)p;
}
EOF
set +e
out_cfg="$("$BIN" --fast "$TMP/proj/sub/a.cc")"
rc_cfg=$?
set -e
assert_eq ".clang-tidy WarningsAsErrors exit code 1" "$rc_cfg" "1"
assert_contains ".clang-tidy upgrades to error" "$out_cfg" "error: use nullptr [modernize-use-nullptr,-warnings-as-errors]"
assert_not_contains ".clang-tidy disables braces check" "$out_cfg" "readability-braces-around-statements"

echo "=== 8. -p compile_commands.json ==="
mkdir -p "$TMP/cdb/inc"
cat > "$TMP/cdb/inc/my_hdr.h" <<'EOF'
struct CdbBase {
  virtual ~CdbBase() = default;
  virtual void run() {}
};
EOF
cat > "$TMP/cdb/main.cc" <<'EOF'
#include "my_hdr.h"
#ifndef FROM_CDB
#error "FROM_CDB not defined"
#endif
struct CdbDerived : CdbBase {
  void run() {}
};
EOF
cat > "$TMP/cdb/compile_commands.json" <<EOF
[
  {
    "directory": "$TMP/cdb",
    "command": "g++ -std=c++23 -Iinc -DFROM_CDB=1 -c main.cc",
    "file": "main.cc"
  }
]
EOF
out_cdb="$("$BIN" -p "$TMP/cdb" "$TMP/cdb/main.cc")"
assert_contains "compile_commands.json enables Tier 2 + -I/-D" "$out_cdb" "[modernize-use-override]"

echo "=== 9. -j 4 parallel multi-file run ==="
mkdir -p "$TMP/par"
for i in 1 2 3 4 5 6; do
  cat > "$TMP/par/f$i.cc" <<EOF
#include <cstddef>
int fn$i(int x) {
  int *p = NULL;
  if (x == x) return 1;
  (void)p;
  return 0;
}
EOF
done
out_j1="$("$BIN" --fast -j 1 "$TMP/par"/f*.cc)"
out_j4="$("$BIN" --fast -j 4 "$TMP/par"/f*.cc)"
assert_eq "parallel -j 4 matches -j 1 exactly" "$out_j4" "$out_j1"

echo "=== 10. Expanded Tier 1 checks, --fix, and aliases ==="
cat > "$TMP/t1_extra.cpp" <<'EOF'
#include <stdio.h>
#include <stdio.h>
#define SQ(x) ((x) * (x))
#define MY_CONST 42
using namespace std;
typedef int my_int;
int foo(void) {
  int arr[4];
  bool flag = 1;
  unsigned long v = 123ul;
  int c = (int)3.14; c = SQ(c++);
  if (flag == true) {
    goto done;
  }
  if (c = 5) {
    arr[0] = c;
  }
  const char *s[] = { "a" "b", "c", "d", "e", "f" };
  try {
    (void)s;
    (void)v;
  } catch (...) {}
done:
  return 0;
}
void bar(int) {
  return;
}
class Acc {
public:
  int a;
public:
  int b;
};
void mislead(int x) {
  if (x > 0)
    x = 1;
    x = 2;
}
EOF
out_t1x="$("$BIN" --fast "$TMP/t1_extra.cpp")"
assert_contains "modernize-deprecated-headers" "$out_t1x" "[modernize-deprecated-headers]"
assert_contains "readability-duplicate-include" "$out_t1x" "[readability-duplicate-include]"
assert_contains "bugprone-macro-repeated-side-effects" "$out_t1x" "[bugprone-macro-repeated-side-effects]"
assert_contains "cppcoreguidelines-macro-usage" "$out_t1x" "[cppcoreguidelines-macro-usage]"
assert_contains "google-build-using-namespace" "$out_t1x" "[google-build-using-namespace]"
assert_contains "modernize-use-using" "$out_t1x" "[modernize-use-using]"
assert_contains "modernize-redundant-void-arg" "$out_t1x" "[modernize-redundant-void-arg]"
assert_contains "modernize-avoid-c-arrays" "$out_t1x" "[modernize-avoid-c-arrays]"
assert_contains "modernize-use-bool-literals" "$out_t1x" "[modernize-use-bool-literals]"
assert_contains "readability-uppercase-literal-suffix" "$out_t1x" "[readability-uppercase-literal-suffix]"
assert_contains "google-readability-casting" "$out_t1x" "[google-readability-casting]"
assert_contains "readability-simplify-boolean-expr" "$out_t1x" "[readability-simplify-boolean-expr]"
assert_contains "cppcoreguidelines-avoid-goto" "$out_t1x" "[cppcoreguidelines-avoid-goto]"
assert_contains "bugprone-assignment-in-if-condition" "$out_t1x" "[bugprone-assignment-in-if-condition]"
assert_contains "bugprone-suspicious-missing-comma" "$out_t1x" "[bugprone-suspicious-missing-comma]"
assert_contains "bugprone-empty-catch" "$out_t1x" "[bugprone-empty-catch]"
assert_contains "readability-named-parameter" "$out_t1x" "[readability-named-parameter]"
assert_contains "readability-redundant-control-flow" "$out_t1x" "[readability-redundant-control-flow]"
assert_contains "readability-redundant-access-specifiers" "$out_t1x" "[readability-redundant-access-specifiers]"
assert_contains "readability-misleading-indentation" "$out_t1x" "[readability-misleading-indentation]"

# Test alias enablement (--checks='-*,cert-dcl16-c,hicpp-avoid-goto')
out_alias="$("$BIN" --fast --checks='-*,cert-dcl16-c,hicpp-avoid-goto' "$TMP/t1_extra.cpp")"
assert_contains "alias cert-dcl16-c enables uppercase-literal-suffix" "$out_alias" "[readability-uppercase-literal-suffix]"
assert_contains "alias hicpp-avoid-goto enables avoid-goto" "$out_alias" "[cppcoreguidelines-avoid-goto]"

# Test --fix on deprecated-headers, redundant-void-arg, uppercase-literal-suffix
cp "$TMP/t1_extra.cpp" "$TMP/t1_fix.cpp"
"$BIN" --fast --checks='-*,modernize-deprecated-headers,modernize-redundant-void-arg,readability-uppercase-literal-suffix' --fix "$TMP/t1_fix.cpp" >/dev/null
fixed_txt="$(cat "$TMP/t1_fix.cpp")"
assert_contains "--fix replaces <stdio.h> with <cstdio>" "$fixed_txt" "#include <cstdio>"
assert_contains "--fix removes redundant void arg" "$fixed_txt" "int foo()"
assert_contains "--fix uppercases literal suffix" "$fixed_txt" "123UL"

echo "=== 11. Expanded Tier 2 semantic EDG IL checks ==="
cat > "$TMP/t2_extra.cpp" <<'EOF'
#include <string>
#include <utility>

enum SmallEnum { E_A = 0, E_B = 1, E_C = 2 };

class PolyBase {
public:
  int base_val = 0;
  virtual void draw() {}
  ~PolyBase() {}
};

struct DerivedNear : PolyBase {
  int extra_val = 0;
  void drax() {}
};

class PublicField {
public:
  int exposed;
  explicit PublicField(const std::string &s) : exposed(static_cast<int>(s.size())) {}
  int helper(int a) { return a + 1; }
};

class RuleOfThreeBroken {
public:
  ~RuleOfThreeBroken() {}
};

[[nodiscard]] int important_val() { return 42; }

void take_base(PolyBase b) { (void)b; }

void sem_body(double d, long long big) {
  int i = d;
  int j = big;
  (void)i;
  (void)j;
  important_val();
  const std::string cs = "hi"; cs.empty();
  std::string moved = std::move(cs);
  (void)moved;
  DerivedNear dn;
  take_base(dn);
}

class NameHolder {
public:
  explicit NameHolder(const std::string &name) : name_(name) {}

private:
  std::string name_;
};
EOF
out_t2x="$("$BIN" --semantic "$TMP/t2_extra.cpp")"
assert_contains "performance-enum-size" "$out_t2x" "[performance-enum-size]"
assert_contains "cppcoreguidelines-virtual-class-destructor" "$out_t2x" "[cppcoreguidelines-virtual-class-destructor]"
assert_contains "bugprone-virtual-near-miss" "$out_t2x" "[bugprone-virtual-near-miss]"
assert_contains "misc-non-private-member-variables-in-classes" "$out_t2x" "[misc-non-private-member-variables-in-classes]"
assert_contains "modernize-pass-by-value" "$out_t2x" "[modernize-pass-by-value]"
assert_contains "readability-convert-member-functions-to-static" "$out_t2x" "[readability-convert-member-functions-to-static]"
assert_contains "modernize-use-equals-default" "$out_t2x" "[modernize-use-equals-default]"
assert_contains "cppcoreguidelines-special-member-functions" "$out_t2x" "[cppcoreguidelines-special-member-functions]"
assert_contains "bugprone-narrowing-conversions" "$out_t2x" "[bugprone-narrowing-conversions]"
# Only `cs.empty()`: [[nodiscard]] is not on the list of clang-tidy 18 or 23.
assert_eq "bugprone-unused-return-value once" "$(grep -cF "[bugprone-unused-return-value]" <<<"$out_t2x")" 1
assert_contains "performance-move-const-arg" "$out_t2x" "[performance-move-const-arg]"
assert_contains "cppcoreguidelines-slicing" "$out_t2x" "[cppcoreguidelines-slicing]"

echo "=== 12. Wave 2 Tier 1 checks + --fix + header checks ==="
cat > "$TMP/wave2_t1.cpp" <<'EOF'
#include <cassert>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace outer { namespace inner { int v = 0; } }

void decl_const(const int x);
void vararg_fn(int a, ...);

class InlineCls {
public:
  inline int get() const { return 1; }
};

void wave2_fn(int *p, std::unique_ptr<int> up, std::vector<std::string> &vec, std::string s) {
  int a = 1, b = 2;
  int magic = 42;
  (void)a; (void)b; (void)magic;
  int *q = const_cast<int *>(p);
  long r = reinterpret_cast<long>(p);
  void *m = malloc(16);
  free(m);
  (void)q; (void)r;

  int n = 0;
  assert(n++);
  char buf[8];
  memset(buf, sizeof(buf), 0);
  int sz = sizeof(sizeof(n));
  (void)sz;
  if (n++ > 0 && n < 10) {}

  std::string_view sv = std::string("tmp");
  std::string bad1('a', 5);
  std::string bad2(s, 0);
  (void)sv; (void)bad1; (void)bad2;

  if (vec.size() == 0) {}
  int val = *up.get();
  (void)val;
  int w = up.get()->operator int();
  (void)w;
  std::string dup = std::string(s.c_str());
  if (s.compare("hi") == 0) {}
  if (s.find("pre") == 0) {}
  if (p != nullptr) delete p;

  std::less<int> cmp;
  (void)cmp;
  int *np = new int(3);
  int sc = static_cast<int>(3.5);
  (void)np; (void)sc; long long wide = static_cast<long long>(sc); (void)wide;
  auto u1 = std::unique_ptr<int>(new int(1));
  auto s1 = std::shared_ptr<int>(new int(2));
  (void)u1; (void)s1;

  vec.push_back(std::string("hi"));
  for (int i = 0; i < 10; ++i) {
    s = s + "x";
    vec.push_back(s);
  }
}
void wave2_fill() {
  std::vector<int> filled;
  for (int i = 0; i < 10; ++i) filled.push_back(i);
}
EOF
out_w2t1="$("$BIN" --fast "$TMP/wave2_t1.cpp")"
assert_contains "modernize-concat-nested-namespaces" "$out_w2t1" "[modernize-concat-nested-namespaces]"
assert_contains "readability-avoid-const-params-in-decls" "$out_w2t1" "[readability-avoid-const-params-in-decls]"
# clang-tidy reports calls of a variadic function, not its declaration.
printf 'void vararg_fn(int a, ...);\nvoid call_va() { vararg_fn(1, 2); }\n' > "$TMP/wave2_va.cpp"
assert_contains "cppcoreguidelines-pro-type-vararg" \
  "$("$BIN" --checks='-*,cppcoreguidelines-pro-type-vararg' "$TMP/wave2_va.cpp" -- -std=c++17)" \
  "[cppcoreguidelines-pro-type-vararg]"
assert_contains "readability-redundant-inline-specifier" "$out_w2t1" "[readability-redundant-inline-specifier]"
assert_contains "readability-isolate-declaration" "$out_w2t1" "[readability-isolate-declaration]"
assert_contains "readability-magic-numbers" "$out_w2t1" "[readability-magic-numbers]"
assert_contains "cppcoreguidelines-pro-type-const-cast" "$out_w2t1" "[cppcoreguidelines-pro-type-const-cast]"
assert_contains "cppcoreguidelines-pro-type-reinterpret-cast" "$out_w2t1" "[cppcoreguidelines-pro-type-reinterpret-cast]"
assert_contains "cppcoreguidelines-no-malloc" "$out_w2t1" "[cppcoreguidelines-no-malloc]"
assert_contains "bugprone-assert-side-effect" "$out_w2t1" "[bugprone-assert-side-effect]"
assert_contains "bugprone-suspicious-memset-usage" "$out_w2t1" "[bugprone-suspicious-memset-usage]"
assert_contains "bugprone-sizeof-expression" "$out_w2t1" "[bugprone-sizeof-expression]"
assert_contains "bugprone-inc-dec-in-conditions" "$out_w2t1" "[bugprone-inc-dec-in-conditions]"
assert_contains "bugprone-dangling-handle" "$out_w2t1" "[bugprone-dangling-handle]"
assert_contains "bugprone-string-constructor" "$out_w2t1" "[bugprone-string-constructor]"
assert_contains "readability-container-size-empty" "$out_w2t1" "[readability-container-size-empty]"
assert_contains "readability-redundant-smartptr-get" "$out_w2t1" "[readability-redundant-smartptr-get]"
assert_contains "readability-redundant-string-cstr" "$out_w2t1" "[readability-redundant-string-cstr]"
assert_contains "readability-string-compare" "$out_w2t1" "[readability-string-compare]"
assert_contains "modernize-use-starts-ends-with" "$out_w2t1" "[modernize-use-starts-ends-with]"
assert_contains "readability-delete-null-pointer" "$out_w2t1" "[readability-delete-null-pointer]"
assert_contains "modernize-use-transparent-functors" "$out_w2t1" "[modernize-use-transparent-functors]"
assert_contains "modernize-use-auto" "$out_w2t1" "[modernize-use-auto]"
assert_contains "modernize-make-unique" "$out_w2t1" "[modernize-make-unique]"
assert_contains "modernize-make-shared" "$out_w2t1" "[modernize-make-shared]"
assert_contains "modernize-use-emplace" "$out_w2t1" "[modernize-use-emplace]"
assert_contains "performance-inefficient-string-concatenation" "$out_w2t1" "[performance-inefficient-string-concatenation]"
assert_contains "performance-inefficient-vector-operation" "$out_w2t1" "[performance-inefficient-vector-operation]"

# Header-specific checks
cat > "$TMP/wave2_hdr.hpp" <<'EOF'
using namespace std;
int bad_hdr_def(int x) { return x + 1; }
EOF
out_hdr="$("$BIN" --fast "$TMP/wave2_hdr.hpp")"
assert_contains "google-global-names-in-headers" "$out_hdr" "[google-global-names-in-headers]"
assert_contains "misc-definitions-in-headers" "$out_hdr" "[misc-definitions-in-headers]"

# Wave 2 --fix (container-size-empty + redundant-smartptr-get)
cat > "$TMP/wave2_fix.cpp" <<'EOF'
void f(auto &v, auto &p) {
  if (v.size() == 0) {
    p.get()->run();
  }
}
EOF
"$BIN" --fast --checks='-*,readability-container-size-empty,readability-redundant-smartptr-get' --fix "$TMP/wave2_fix.cpp" >/dev/null
w2_fixed="$(cat "$TMP/wave2_fix.cpp")"
assert_contains "--fix container-size-empty" "$w2_fixed" "v.empty()"
assert_contains "--fix redundant-smartptr-get" "$w2_fixed" "p->run()"

echo "=== 13. Wave 2 Tier 2 semantic EDG IL checks ==="
cat > "$TMP/wave2_t2.cpp" <<'EOF'
#include <string>
#include <vector>

namespace helper_ns {
int unused_sym = 1;
}
using helper_ns::unused_sym;

class OldNonCopyable {
  OldNonCopyable(const OldNonCopyable &);
public:
  int x = 0;
  int read_x() { return x; }
};

std::string no_auto_move() {
  const std::string res = "hello";
  return res;
}

void wave2_sem(const std::vector<std::string> &v, int a, int b, signed char sc, bool *bp) {
  for (auto s : v) {
    (void)s;
  }
  double d = a / b;
  long long prod = a * b;
  int widened = sc;
  if (bp) {
    (void)d; (void)prod; (void)widened;
  }
  int flag = 1;
  while (flag) {
    int local = 0;
    (void)local;
  }
}
EOF
out_w2t2="$("$BIN" --semantic "$TMP/wave2_t2.cpp")"
assert_contains "misc-unused-using-decls" "$out_w2t2" "[misc-unused-using-decls]"
assert_contains "modernize-use-equals-delete" "$out_w2t2" "[modernize-use-equals-delete]"
assert_contains "readability-make-member-function-const" "$out_w2t2" "[readability-make-member-function-const]"
# clang-tidy 23: a returned local of the return type itself is elided (positives: ext/audit2.sh)
assert_not_contains "performance-no-automatic-move" "$out_w2t2" "[performance-no-automatic-move]"
assert_contains "performance-for-range-copy" "$out_w2t2" "[performance-for-range-copy]"
assert_contains "bugprone-integer-division" "$out_w2t2" "[bugprone-integer-division]"
assert_contains "bugprone-implicit-widening-of-multiplication-result" "$out_w2t2" "[bugprone-implicit-widening-of-multiplication-result]"
assert_contains "bugprone-signed-char-misuse" "$out_w2t2" "[bugprone-signed-char-misuse]"
assert_contains "bugprone-bool-pointer-implicit-conversion" "$out_w2t2" "[bugprone-bool-pointer-implicit-conversion]"
assert_contains "bugprone-infinite-loop" "$out_w2t2" "[bugprone-infinite-loop]"

echo "=== 14. Wave 3 Tier 1 checks + --fix ==="
cat > "$TMP/wave3_t1.cpp" <<'EOF'
#include "impl.cpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#define MULTI_STMT(x) x = 1; x = 2;

class _ReservedName {
  DISALLOW_COPY_AND_ASSIGN(_ReservedName);
};

void wave3_fn(int a, int b, int c, double d, char *dst, const char *src,
              std::vector<int> &v, std::string &s, void *vp) {
  pthread_kill(0, SIGTERM); if (a) MULTI_STMT(a);
  int *ip = static_cast<int *>(static_cast<void *>(vp));
  (void)ip;
  if (a < b < c) {}
  v.erase(std::remove(v.begin(), v.end(), 1));
  int rounded = static_cast<int>(d + 0.5);
  (void)rounded;
  auto lam = []() { return __func__; };
  (void)lam;
  memcpy(dst, src, strlen(src));
  if (pthread_mutex_lock(nullptr) < 0) {}
  v.empty();
  if (strcmp(dst, src)) {}
  do {
    continue;
  } while (0);
  std::runtime_error("forgot throw");

  auto bound = std::bind(lam);
  std::auto_ptr<int> ap;
  std::random_shuffle(v.begin(), v.end());
  bool same = std::is_same<int, int>::value;
  (void)bound; (void)ap; (void)same;

  int *dp = &v[0];
  (void)dp;
  if (a and b) {}
  std::string empty_s = "";
  (void)empty_s;
  if (a < b) a = b;
  auto pos = s.find("x");
  (void)pos;
  std::cout << "hi" << std::endl;
  assert(sizeof(int) > 0);
}
EOF
out_w3t1="$("$BIN" --fast "$TMP/wave3_t1.cpp")"
assert_contains "bugprone-suspicious-include" "$out_w3t1" "[bugprone-suspicious-include]"
assert_contains "bugprone-multiple-statement-macro" "$out_w3t1" "[bugprone-multiple-statement-macro]"
assert_contains "bugprone-reserved-identifier" "$out_w3t1" "[bugprone-reserved-identifier]"
assert_contains "modernize-replace-disallow-copy-and-assign-macro" "$out_w3t1" "[modernize-replace-disallow-copy-and-assign-macro]"
assert_contains "bugprone-bad-signal-to-kill-thread" "$out_w3t1" "[bugprone-bad-signal-to-kill-thread]"
assert_contains "bugprone-casting-through-void" "$out_w3t1" "[bugprone-casting-through-void]"
assert_contains "bugprone-chained-comparison" "$out_w3t1" "[bugprone-chained-comparison]"
assert_contains "bugprone-inaccurate-erase" "$out_w3t1" "[bugprone-inaccurate-erase]"
assert_contains "bugprone-incorrect-roundings" "$out_w3t1" "[bugprone-incorrect-roundings]"
assert_contains "bugprone-lambda-function-name" "$out_w3t1" "[bugprone-lambda-function-name]"
assert_contains "bugprone-not-null-terminated-result" "$out_w3t1" "[bugprone-not-null-terminated-result]"
assert_contains "bugprone-posix-return" "$out_w3t1" "[bugprone-posix-return]"
assert_contains "bugprone-standalone-empty" "$out_w3t1" "[bugprone-standalone-empty]"
assert_contains "bugprone-suspicious-string-compare" "$out_w3t1" "[bugprone-suspicious-string-compare]"
assert_contains "bugprone-terminating-continue" "$out_w3t1" "[bugprone-terminating-continue]"
assert_contains "bugprone-throw-keyword-missing" "$out_w3t1" "[bugprone-throw-keyword-missing]"
assert_contains "modernize-avoid-bind" "$out_w3t1" "[modernize-avoid-bind]"
assert_contains "modernize-replace-auto-ptr" "$out_w3t1" "[modernize-replace-auto-ptr]"
assert_contains "modernize-replace-random-shuffle" "$out_w3t1" "[modernize-replace-random-shuffle]"
assert_contains "modernize-type-traits" "$out_w3t1" "[modernize-type-traits]"
assert_contains "readability-container-data-pointer" "$out_w3t1" "[readability-container-data-pointer]"
# Like clang-tidy, nothing is reported until the options list some operators.
assert_not_contains "operators-representation needs options" "$out_w3t1" "[readability-operators-representation]"
assert_contains "readability-operators-representation" \
  "$("$BIN" --fast --config="{Checks: '-*,readability-operators-representation', CheckOptions: {readability-operators-representation.BinaryOperators: '&&'}}" "$TMP/wave3_t1.cpp")" \
  "[readability-operators-representation]"
assert_contains "readability-redundant-string-init" "$out_w3t1" "[readability-redundant-string-init]"
assert_contains "readability-use-std-min-max" "$out_w3t1" "[readability-use-std-min-max]"
assert_contains "performance-faster-string-find" "$out_w3t1" "[performance-faster-string-find]"
assert_contains "performance-avoid-endl" "$out_w3t1" "[performance-avoid-endl]"
assert_contains "misc-static-assert" "$out_w3t1" "[misc-static-assert]"

# Wave 3 header check: bugprone-dynamic-static-initializers
cat > "$TMP/wave3_hdr.hpp" <<'EOF'
inline int get_s() {
  static int counter = 0;
  return counter;
}
EOF
out_w3h="$("$BIN" --fast "$TMP/wave3_hdr.hpp")"
assert_contains "bugprone-dynamic-static-initializers" "$out_w3h" "[bugprone-dynamic-static-initializers]"

# Wave 3 --fix (auto_ptr, container-data-pointer, faster-string-find, avoid-endl)
cat > "$TMP/wave3_fix.cpp" <<'EOF'
void f(auto &v, auto &s, auto &os) {
  std::auto_ptr<int> p;
  int *d = &v[0];
  auto idx = s.find("z");
  os << idx << std::endl;
}
EOF
"$BIN" --fast --checks='-*,modernize-replace-auto-ptr,readability-container-data-pointer,performance-faster-string-find,performance-avoid-endl' --fix "$TMP/wave3_fix.cpp" >/dev/null
w3_fixed="$(cat "$TMP/wave3_fix.cpp")"
assert_contains "--fix auto_ptr -> unique_ptr" "$w3_fixed" "std::unique_ptr<int> p;"
assert_contains "--fix &v[0] -> v.data()" "$w3_fixed" "int *d = v.data();"
assert_contains "--fix find(\"z\") -> find('z')" "$w3_fixed" "s.find('z')"
assert_contains "--fix std::endl -> '\\n'" "$w3_fixed" "os << idx << '\\n';"

echo "=== 15. Wave 3 Tier 2 semantic EDG IL checks ==="
cat > "$TMP/wave3_t2.cpp" <<'EOF'
#include <string>

int g_mutable_global = 0;

struct Pair {
  int a, b;
  Pair(int x, int y) : a(x), b(y) {}
  Pair() { Pair(0, 0); }
  static int sfn() { return 1; }
};

Pair make_pair_val(int x, int y) {
  return Pair(x, y);
}

const std::string &bad_ref_ret(const std::string &in) {
  return in;
}

const std::string &get_global_str();

void wave3_sem(Pair p) {
  int uninit_x;
  (void)uninit_x;
  int could_be_const = 5;
  int res = could_be_const + 1;
  (void)res;
  std::string unused_str("hi");
  std::string copy_from_ref = get_global_str();
  (void)copy_from_ref;
  std::string s;
  int code = 65;
  s = code;
  int v = p.sfn();
  (void)v;
}
EOF
out_w3t2="$("$BIN" --semantic "$TMP/wave3_t2.cpp")"
assert_contains "cppcoreguidelines-avoid-non-const-global-variables" "$out_w3t2" "[cppcoreguidelines-avoid-non-const-global-variables]"
assert_contains "bugprone-undelegated-constructor" "$out_w3t2" "[bugprone-undelegated-constructor]"
assert_contains "modernize-return-braced-init-list" "$out_w3t2" "[modernize-return-braced-init-list]"
assert_contains "bugprone-return-const-ref-from-parameter" "$out_w3t2" "[bugprone-return-const-ref-from-parameter]"
assert_contains "cppcoreguidelines-init-variables" "$out_w3t2" "[cppcoreguidelines-init-variables]"
assert_contains "misc-const-correctness" "$out_w3t2" "[misc-const-correctness]"
assert_contains "bugprone-unused-local-non-trivial-variable" "$out_w3t2" "[bugprone-unused-local-non-trivial-variable]"
assert_contains "performance-unnecessary-copy-initialization" "$out_w3t2" "[performance-unnecessary-copy-initialization]"
assert_contains "bugprone-string-integer-assignment" "$out_w3t2" "[bugprone-string-integer-assignment]"
assert_contains "readability-static-accessed-through-instance" "$out_w3t2" "[readability-static-accessed-through-instance]"

echo "=== 16. Wave 4 Tier 1 checks + --fix + header checks + aliases ==="
cat > "$TMP/wave4_t1.cpp" <<'EOF'
#define ENUM_A 1
#define ENUM_B 2

#ifndef FOO
#ifndef FOO
int dup_pp = 0;
#endif
#endif

// TODO: fix this without username

static int file_static_helper() { return 1; }

void *operator new(size_t sz);

void sig_cb(int) {
  printf("in signal\n");
}

void too_many_params(int a, int b, int c, int d, int e, int f, int g) {
  (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g;
}

struct BadAssign {
  int *p;
  BadAssign &operator=(const BadAssign &rhs) {
    delete p;
    p = new int(*rhs.p);
    return *this;
  }
};

void wave4_fn(std::vector<int> &v, std::set<int> &st, std::unique_ptr<int> &a,
              std::unique_ptr<int> &b, void (*fp)(), int x, int y, int z) throw() {
  auto it = std::find(st.begin(), st.end(), 3);
  double dv = sin(1.0f);
  std::ios_base::io_state ios_st;
  for (size_t i = 0; i < v.size(); ++i) {}
  int mn = std::min(x, std::min(y, z));
  const char *raw = "C:\\path\\to\\file";
  std::vector<int>(v).swap(v);
  static_assert(sizeof(int) > 0, "");
  std::lock_guard<std::mutex> lk(mtx);
  double pi = 3.14159265;
  printf("hello %d\n", x);
  bool unc = std::uncaught_exception();
  auto pr = std::make_pair<int, int>(1, 2);
  long lv = 10;
  a.reset(b.release());
  bool rc = static_cast<bool>(true);
  auto ptr = &x;
  (**fp)(); /* one `*` on a pointer is not redundant to clang-tidy */
  bool has = st.find(1) != st.end();
  bool ib = 1;
  if (x > 0) { if (x > 0) { ++x; } }
  signal(SIGINT, sig_cb);
  int cmp = memcmp(&x, &y, sizeof(x));
  switch (x) { case 1: break; }
  do { ++x; } while (x < 0);
  asm("nop");
  int r = rand();
  srand(42);
  system("echo hi");
  int num = atoi("123");
  for (float f = 0.0f; f < 1.0f; f += 0.1f) {}
}
int sum_all(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i) s += v[i];
  return s;
}
EOF
out_w4t1="$("$BIN" --fast "$TMP/wave4_t1.cpp")"
assert_contains "performance-inefficient-algorithm" "$out_w4t1" "[performance-inefficient-algorithm]"
assert_contains "performance-type-promotion-in-math-fn" "$out_w4t1" "[performance-type-promotion-in-math-fn]"
assert_contains "modernize-deprecated-ios-base-aliases" "$out_w4t1" "[modernize-deprecated-ios-base-aliases]"
assert_contains "modernize-loop-convert" "$out_w4t1" "[modernize-loop-convert]"
assert_contains "modernize-macro-to-enum" "$out_w4t1" "[modernize-macro-to-enum]"
assert_contains "modernize-min-max-use-initializer-list" "$out_w4t1" "[modernize-min-max-use-initializer-list]"
assert_contains "modernize-raw-string-literal" "$out_w4t1" "[modernize-raw-string-literal]"
assert_contains "modernize-shrink-to-fit" "$out_w4t1" "[modernize-shrink-to-fit]"
assert_contains "modernize-unary-static-assert" "$out_w4t1" "[modernize-unary-static-assert]"
assert_contains "modernize-use-noexcept" "$out_w4t1" "[modernize-use-noexcept]"
assert_contains "modernize-use-scoped-lock" "$out_w4t1" "[modernize-use-scoped-lock]"
assert_contains "modernize-use-std-numbers" "$out_w4t1" "[modernize-use-std-numbers]"
assert_contains "modernize-use-std-print" "$out_w4t1" "[modernize-use-std-print]"
assert_contains "modernize-use-uncaught-exceptions" "$out_w4t1" "[modernize-use-uncaught-exceptions]"
assert_contains "google-build-explicit-make-pair" "$out_w4t1" "[google-build-explicit-make-pair]"
assert_contains "google-runtime-int" "$out_w4t1" "[google-runtime-int]"
assert_contains "google-readability-todo" "$out_w4t1" "[google-readability-todo]"
assert_contains "misc-uniqueptr-reset-release" "$out_w4t1" "[misc-uniqueptr-reset-release]"
assert_contains "misc-new-delete-overloads" "$out_w4t1" "[misc-new-delete-overloads]"
assert_contains "misc-use-anonymous-namespace" "$out_w4t1" "[misc-use-anonymous-namespace]"
# Parameters have no limit by default, as in clang-tidy.
assert_not_contains "readability-function-size default" "$out_w4t1" "[readability-function-size]"
assert_contains "readability-function-size" \
  "$("$BIN" --fast --config="{Checks: '-*,readability-function-size', CheckOptions: {readability-function-size.ParameterThreshold: 6}}" "$TMP/wave4_t1.cpp")" \
  "function 'too_many_params' exceeds recommended size/complexity thresholds"
assert_contains "readability-redundant-casting" "$out_w4t1" "[readability-redundant-casting]"
assert_contains "readability-redundant-preprocessor" "$out_w4t1" "[readability-redundant-preprocessor]"
assert_contains "readability-qualified-auto" "$out_w4t1" "[readability-qualified-auto]"
# Only a repeated `*` is redundant to clang-tidy 18 and 23: the fixture has `(**fp)()`.
assert_contains "readability-redundant-function-ptr-dereference" "$out_w4t1" "[readability-redundant-function-ptr-dereference]"
assert_contains "readability-container-contains" "$out_w4t1" "[readability-container-contains]"
assert_contains "readability-implicit-bool-conversion" "$out_w4t1" "[readability-implicit-bool-conversion]"
assert_contains "bugprone-redundant-branch-condition" "$out_w4t1" "[bugprone-redundant-branch-condition]"
assert_contains "bugprone-signal-handler" "$out_w4t1" "[bugprone-signal-handler]"
assert_contains "bugprone-suspicious-memory-comparison" "$out_w4t1" "[bugprone-suspicious-memory-comparison]"
assert_contains "bugprone-switch-missing-default-case" "$out_w4t1" "[bugprone-switch-missing-default-case]"
assert_contains "bugprone-unhandled-self-assignment" "$out_w4t1" "[bugprone-unhandled-self-assignment]"
assert_contains "cppcoreguidelines-avoid-do-while" "$out_w4t1" "[cppcoreguidelines-avoid-do-while]"
assert_contains "hicpp-no-assembler" "$out_w4t1" "[hicpp-no-assembler]"
assert_contains "cert-msc50-cpp" "$out_w4t1" "[cert-msc50-cpp]"
assert_contains "cert-msc51-cpp" "$out_w4t1" "[cert-msc51-cpp]"
assert_contains "cert-env33-c" "$out_w4t1" "[cert-env33-c]"
assert_contains "cert-err34-c" "$out_w4t1" "[cert-err34-c]"
assert_contains "cert-flp30-c" "$out_w4t1" "[cert-flp30-c]"

# Wave 4 header check: google-build-namespaces + cert-dcl59-cpp alias
cat > "$TMP/wave4_hdr.hpp" <<'EOF'
namespace {
int hidden = 1;
}
EOF
out_w4h="$("$BIN" --fast --checks='-*,cert-dcl59-cpp' "$TMP/wave4_hdr.hpp")"
assert_contains "google-build-namespaces via cert-dcl59-cpp alias" "$out_w4h" "[google-build-namespaces]"

# Wave 4 --fix (unary-static-assert, use-noexcept, use-uncaught-exceptions)
cat > "$TMP/wave4_fix.cpp" <<'EOF'
void f() throw() {
  static_assert(sizeof(int) > 0, "");
  bool u = std::uncaught_exception();
  (void)u;
}
EOF
"$BIN" --fast --checks='-*,modernize-unary-static-assert,modernize-use-noexcept,modernize-use-uncaught-exceptions' --fix "$TMP/wave4_fix.cpp" >/dev/null
w4_fixed="$(cat "$TMP/wave4_fix.cpp")"
assert_contains "--fix throw() -> noexcept" "$w4_fixed" "void f() noexcept {"
assert_contains "--fix unary static_assert" "$w4_fixed" "static_assert(sizeof(int) > 0);"
assert_contains "--fix uncaught_exceptions" "$w4_fixed" "std::uncaught_exceptions()"

echo "=== 17. Wave 4 Tier 2 semantic EDG IL checks ==="
cat > "$TMP/wave4_t2.cpp" <<'EOF'
#include <cstdint>

struct Err { int code; };

struct Resource {
  int val;
  Resource(int v) : val(v) {}
  Resource(Resource &&o) : val(o.val) {}
  ~Resource() noexcept(false) {}
  void operator=(const Resource &o) { val = o.val; }
  int get() const { return val; }
};

void swap(Resource &a, Resource &b) {
  int t = a.val; a.val = b.val; b.val = t;
}

struct Poly {
  virtual ~Poly() = default;
  virtual int calc(int x = 1) { return x; }
};

int fact(int n) {
  return n <= 1 ? 1 : n * fact(n - 1);
}

int swap_params(int width, int height) {
  return width + height;
}

void cast_and_catch(std::uintptr_t addr) {
  int *p = reinterpret_cast<int *>(addr);
  (void)p;
  try {
    throw Err{1};
  } catch (Err e) {
    (void)e;
  }
}

void sink_one(int);
void two_ints(int width, int depth) {
  sink_one(width);
  sink_one(depth + 1);
  int *unused_ptr = nullptr;
  (void)unused_ptr;
}
EOF
out_w4t2="$("$BIN" --semantic "$TMP/wave4_t2.cpp")"
assert_contains "performance-noexcept-move-constructor" "$out_w4t2" "[performance-noexcept-move-constructor]"
# clang-tidy 23: an explicit noexcept(false) is meant (positives: ext/audit2.sh)
assert_not_contains "performance-noexcept-destructor" "$out_w4t2" "[performance-noexcept-destructor]"
assert_contains "performance-noexcept-swap" "$out_w4t2" "[performance-noexcept-swap]"
assert_contains "performance-no-int-to-ptr" "$out_w4t2" "[performance-no-int-to-ptr]"
assert_contains "misc-unconventional-assign-operator" "$out_w4t2" "[misc-unconventional-assign-operator]"
assert_contains "misc-no-recursion" "$out_w4t2" "[misc-no-recursion]"
# clang-tidy 23: a trivial type may be caught by value (positives: ext/audit2.sh)
assert_not_contains "misc-throw-by-value-catch-by-reference" "$out_w4t2" "[misc-throw-by-value-catch-by-reference]"
assert_contains "google-default-arguments" "$out_w4t2" "[google-default-arguments]"
assert_contains "bugprone-easily-swappable-parameters" "$out_w4t2" "[bugprone-easily-swappable-parameters]"
assert_contains "modernize-use-nodiscard" "$out_w4t2" "[modernize-use-nodiscard]"

echo "=== 18. Wave 5 checks (expected lines are clang-tidy 18's) ==="
w5_checks='-*,readability-avoid-nested-conditional-operator,readability-avoid-unconditional-preprocessor-if,readability-avoid-return-with-void-value,readability-misplaced-array-index,readability-simplify-subscript-expr,readability-uniqueptr-delete-release,misc-unused-alias-decls,misc-non-copyable-objects,misc-misleading-bidirectional,bugprone-suspicious-realloc-usage,bugprone-string-literal-with-embedded-nul,bugprone-*-array-mismatch,bugprone-misplaced-*-alloc,bugprone-unsafe-functions,cert-err52-cpp,cert-dcl58-cpp,cppcoreguidelines-avoid-capturing-lambda-coroutines,google-readability-avoid-underscore-in-googletest-name'
cat > "$TMP/w5.cpp" <<'EOF'
#include <csetjmp>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#if 0
int dead;
#endif
#if (1)
#endif

namespace fs_alias = std;
namespace used_alias = std;
used_alias::string g_s;

int nested(int a, int b) { return a ? (b ? 1 : 2) : 3; }
void vret();
void vcall() { return vret(); }
int idx(int *p) { return 0[p] + 1["ab"]; }
int sub(std::string &s) { return s.data()[1]; }
void urel(std::unique_ptr<int> p) { delete p.release(); }
void ral(void *p, void *q, size_t n) { p = std::realloc(p, n); q = realloc(p, n); }
const char *nul = "a\0b";
std::string nul2 = "\x00";
const char ok_nul[] = "ab\0";
std::string_view sv1 = nullptr;
std::string_view sv2{nullptr};
void ptrs() {
  std::unique_ptr<int> a(new int[3]);
  std::unique_ptr<int[]> b(new int[3]);
  std::shared_ptr<int> c(new int[3]);
}
void al(char *s, int n) {
  void *a = malloc(strlen(s + 1));
  void *b = malloc(strlen(s) + 1);
  char *c = (char *)malloc(n) + 10;
  char *d = new char[strlen(s + 1)];
}
void unsafe(char *d, const char *s, FILE *f) {
  gets(d);
  rewind(f);
  setbuf(f, d);
  asctime(nullptr);
}
jmp_buf env;
void jmp() { if (setjmp(env)) return; longjmp(env, 1); }
namespace std { int injected; }
void deref(FILE *f) { FILE copy = *f; }
void byval(FILE f);
void wait(std::condition_variable &cv, std::unique_lock<std::mutex> &l, bool r) {
  if (r) { cv.wait(l); }
  while (r) { cv.wait(l); }
  cv.wait(l, [&] { return r; });
}
EOF
cat > "$TMP/w5b.cpp" <<'EOF'
namespace a {
namespace b {
int x;
int y;
}
}  // namespace wrong
namespace {
int q;
int r;
}
namespace one { int z; }
#define TEST(a, b) void a##b()
#define TEST_F(a, b) void a##b##f()
TEST(Foo_Test, Bar) {}
TEST(Foo, DISABLED_Bar_baz) {}
TEST_F(Foo, DISABLED_Ok) {}
struct Task { };
void lam(int v) {
  auto c = [v]() -> Task { co_return; };
}
// ‮ rtl
EOF
for f in w5 w5b; do
  "$BIN" --fast --checks="$w5_checks" "$TMP/$f.cpp" > "$TMP/$f.raw" || true
  sed -n "s/.*$f\.cpp://p" "$TMP/$f.raw" > "$TMP/$f.out"
done
cat > "$TMP/w5.want" <<'EOF'
11:2: warning: preprocessor condition is always 'false', consider removing both the condition and its contents [readability-avoid-unconditional-preprocessor-if]
14:2: warning: preprocessor condition is always 'true', consider removing condition but leaving its contents [readability-avoid-unconditional-preprocessor-if]
17:11: warning: namespace alias decl 'fs_alias' is unused [misc-unused-alias-decls]
21:40: warning: conditional operator is used as sub-expression of parent conditional operator, refrain from using nested conditional operators [readability-avoid-nested-conditional-operator]
23:16: warning: return statement within a void function should not have a specified return value [readability-avoid-return-with-void-value]
24:26: warning: confusing array subscript expression, usually the index is inside the [] [readability-misplaced-array-index]
24:33: warning: confusing array subscript expression, usually the index is inside the [] [readability-misplaced-array-index]
25:36: warning: accessing an element of the container does not require a call to 'data()'; did you mean to use 'operator[]'? [readability-simplify-subscript-expr]
26:37: warning: prefer '= nullptr' to reset 'unique_ptr<>' objects [readability-uniqueptr-delete-release]
27:44: warning: 'p' may be set to null if 'realloc' fails, which may result in a leak of the original buffer [bugprone-suspicious-realloc-usage]
29:20: warning: truncated string literal with embedded NUL character [bugprone-string-literal-with-embedded-nul]
34:26: warning: unique pointer to non-array is initialized with array [bugprone-unique-ptr-array-mismatch]
36:26: warning: shared pointer to non-array is initialized with array [bugprone-shared-ptr-array-mismatch]
39:13: warning: addition operator is applied to the argument of strlen instead of its result [bugprone-misplaced-operator-in-strlen-in-alloc]
41:13: warning: arithmetic operation is applied to the result of malloc() instead of its size-like argument [bugprone-misplaced-pointer-arithmetic-in-alloc]
42:13: warning: addition operator is applied to the argument of strlen instead of its result [bugprone-misplaced-operator-in-strlen-in-alloc]
45:3: warning: function 'gets' is insecure, was deprecated and removed in C11 and C++14; 'fgets' should be used instead [bugprone-unsafe-functions]
46:3: warning: function 'rewind' has no error detection; 'fseek' should be used instead [bugprone-unsafe-functions]
47:3: warning: function 'setbuf' has no error detection; 'setvbuf' should be used instead [bugprone-unsafe-functions]
48:3: warning: function 'asctime' is not bounds-checking and non-reentrant; 'strftime' should be used instead [bugprone-unsafe-functions]
51:18: warning: do not call 'setjmp'; consider using exception handling instead [cert-err52-cpp]
51:39: warning: do not call 'longjmp'; consider using exception handling instead [cert-err52-cpp]
52:21: warning: modification of 'std' namespace can result in undefined behavior [cert-dcl58-cpp]
53:28: warning: 'copy' declared as type 'FILE', which is unsafe to copy; did you mean 'FILE *'? [misc-non-copyable-objects]
53:35: warning: expression has opaque data structure type 'FILE'; type should only be used as a pointer and not dereferenced [misc-non-copyable-objects]
54:17: warning: 'f' declared as type 'FILE', which is unsafe to copy; did you mean 'FILE *'? [misc-non-copyable-objects]
EOF
cat > "$TMP/w5b.want" <<'EOF'
14:6: warning: avoid using "_" in test suite name "Foo_Test" according to Googletest FAQ [google-readability-avoid-underscore-in-googletest-name]
15:11: warning: avoid using "_" in test name "Bar_baz" according to Googletest FAQ [google-readability-avoid-underscore-in-googletest-name]
19:12: warning: coroutine lambda may cause use-after-free, avoid captures or ensure lambda closure object has guaranteed lifetime [cppcoreguidelines-avoid-capturing-lambda-coroutines]
21:1: warning: comment contains misleading bidirectional Unicode characters [misc-misleading-bidirectional]
EOF
assert_eq "wave5 diagnostics" "$(cat "$TMP/w5.out")" "$(cat "$TMP/w5.want")"
assert_eq "wave5 googletest, coroutine, bidi" "$(cat "$TMP/w5b.out")" "$(cat "$TMP/w5b.want")"

# Constructs the checks above must leave alone.
cat > "$TMP/w5ok.cpp" <<'EOF'
#include <memory>
#if FOO
#endif
namespace used = std;
used::size_t sz;
int a(int x, int (*f)(int)) { return x ? f(x > 1 ? 1 : 2) : 0; }
void b() { auto l = [] { return 1; }; (void)l; return; }
void c(int *p, unsigned n) {
  int *old = p;
  p = (int *)realloc(p, n);
  std::unique_ptr<int[]> u(new int[3]);
  void *m = malloc(strlen("x") + 1);
  obj.rewind(); s->gets(x);
}
namespace std { template <> struct hash<int> {}; }
EOF
out_w5ok="$("$BIN" --fast --checks="$w5_checks" "$TMP/w5ok.cpp")"
assert_not_contains "wave5 negatives" "$out_w5ok" "warning:"

{
  echo 'namespace a {'; for i in $(seq 1 12); do echo "int v$i;"; done; echo '}'
  echo 'namespace b::c {'; for i in $(seq 1 12); do echo "int x$i;"; done; echo '}  // namespace wrong'
  echo 'namespace {'; for i in $(seq 1 12); do echo "int w$i;"; done; echo '}  // anonymous namespace'
} > "$TMP/w5ns.cpp"
out_w5ns="$("$BIN" --fast --checks='-*,google-readability-namespace-comments' "$TMP/w5ns.cpp")"
assert_contains "namespace comment missing" "$out_w5ns" "14:1: warning: namespace 'a' not terminated with a closing comment"
assert_contains "namespace comment wrong" "$out_w5ns" "28:2: warning: namespace 'b::c' ends with a comment that refers to a wrong namespace 'wrong'"
assert_not_contains "anonymous namespace comment ok" "$out_w5ns" ":42:"
"$BIN" --fast --checks='-*,google-readability-namespace-comments' --fix "$TMP/w5ns.cpp" >/dev/null || true
assert_contains "--fix namespace comment" "$(cat "$TMP/w5ns.cpp")" "}  // namespace a"

cat > "$TMP/w5sem.cpp" <<'EOF'
struct C { const int a = 0; int &r; const int *p; int v; };
EOF
out_w5sem="$("$BIN" --semantic --checks='-*,cppcoreguidelines-avoid-const-or-ref-data-members' "$TMP/w5sem.cpp")"
assert_contains "const data member" "$out_w5sem" "member 'a' is const qualified"
assert_contains "reference data member" "$out_w5sem" "member 'r' is a reference"
assert_not_contains "pointer to const member" "$out_w5sem" "member 'p'"

# Wave 5 aliases
for alias in cert-err09-cpp cert-err61-cpp cert-dcl54-cpp cert-msc30-c cert-msc32-c cert-msc54-cpp \
  cert-exp42-c cert-flp37-c cert-msc24-c cert-msc33-c cert-fio38-c \
  cppcoreguidelines-c-copy-assignment-signature cppcoreguidelines-macro-to-enum \
  cppcoreguidelines-non-private-member-variables-in-classes; do
  assert_contains "alias $alias" "$("$BIN" --list-checks --checks="-*,$alias")" "$alias"
done

echo "=== 19. --fix positions after non-ASCII text and a BOM ==="
printf '\xef\xbb\xbfvoid *q = 0;\nconst char *s = "\xc2\xab\xe2\x80\xa6"; void *p = 0 ;\n' > "$TMP/u8.cpp"
"$BIN" --fast --checks='-*,modernize-use-nullptr' --fix "$TMP/u8.cpp" >/dev/null || true
assert_eq "fix positions" "$(cat "$TMP/u8.cpp")" "$(printf '\xef\xbb\xbfvoid *q = nullptr;\nconst char *s = "\xc2\xab\xe2\x80\xa6"; void *p = nullptr ;')"
printf 'struct B { virtual void f(); };\nstruct D : B { /* \xc2\xab\xc2\xbb */ void f(); };\n' > "$TMP/u8o.cpp"
"$BIN" --semantic --checks='-*,modernize-use-override' --fix "$TMP/u8o.cpp" >/dev/null || true
assert_contains "semantic fix position" "$(cat "$TMP/u8o.cpp")" 'void f() override; };'

echo ""
echo "=== 20. Wave 6 checks (positions taken from clang-tidy 18) ==="
cat > "$TMP/w6.cpp" <<'W6'
struct Base { virtual void f() {} int b = 0; };
struct Mid : Base { void f() override {} };
struct Leaf : Mid { void f() override { Base::f(); } };
union U { int i; float f; };
int uni(U u) { return u.i; }
int arith(int *p, int n) { p = p + 1; ++p; return p[n]; }
void take(const int *);
void decay() { int a[4] = {}; take(a); int i = 1; a[i] = 0; a[2] = 0; }
int bits(int x, unsigned u) { return (x & 1) + (u << 2) + (x >> 1) + ~x; }
struct NotEx {};
void th() { throw NotEx(); }
void th2() { throw 1; }
Leaf *down(Base *b) { return static_cast<Leaf *>(b); }
struct Copy { Copy() {} Copy(const Copy &) {} };
struct Derived : Copy { Derived(const Derived &o) {} };
void loop(long n) { for (int i = 0; i < n; ++i) {} }
struct Str { Str() {} Str(const Str &) {} Str(Str &&) noexcept {} };
struct Mv { Str s; Mv(Mv &&o) : s(o.s) {} };
struct NoInit { int x; int *p; int y = 0; NoInit() {} };
struct Dflt { int v; int w; Dflt() : v(0), w(2) {} };
struct Red { Str s; Red() : s() {} };
W6
cat > "$TMP/w6tok.cpp" <<'W6'
#include <csignal>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <pthread.h>
#include <threads.h>
#include <vector>
std::vector<const int> vc;
void mt(const time_t *t) { std::localtime(t); rand(); getenv("A"); exit(1); }
void ca() { pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, nullptr); }
namespace { static int sv; static void sf() {} struct S { static int m; }; int S::m; }
void cw(cnd_t *c, mtx_t *m, int r) { if (r) { cnd_wait(c, m); } while (r) { cnd_wait(c, m); } }
void cw2(std::condition_variable &cv, std::unique_lock<std::mutex> &l, int r) { if (r) cv.wait(l); }
#define TYPED_TEST_CASE(a, b) int a##_t
TYPED_TEST_CASE(Suite, int);
W6
cat > "$TMP/w6ns.cpp" <<'W6'
namespace app {
struct Base { bool ok() const { return true; } };
struct Derived : Base {};
bool use(Derived d) { return d.ok(); }
bool same(const char *s, char c) { return s[0] == c; }
const char *pick(const char *p) { return p; }
int wid(signed char c) { int v = c; return v; }
int loop(int *p) { while (p[1]) return 1; return 0; }
}
W6
out_w6=$("$BIN" --semantic "--checks=-*,bugprone-parent-virtual-call,cppcoreguidelines-pro-bounds-array-to-pointer-decay,cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-type-member-init,cppcoreguidelines-pro-type-static-cast-downcast,cppcoreguidelines-pro-type-union-access,hicpp-exception-baseclass,hicpp-signed-bitwise,modernize-use-default-member-init,performance-move-constructor-init,readability-redundant-member-init" "$TMP/w6.cpp" -- -std=c++17 2>&1 || true)
out_w6t=$("$BIN" --fast "--checks=-*,concurrency-mt-unsafe,concurrency-thread-canceltype-asynchronous,portability-std-allocator-const,readability-static-definition-in-anonymous-namespace" "$TMP/w6tok.cpp" 2>&1 || true)
assert_eq "bugprone-parent-virtual-call at 3:41" "$(grep -F "w6.cpp:3:41: " <<<"$out_w6" | grep -cF "[bugprone-parent-virtual-call]")" 1
assert_eq "cppcoreguidelines-pro-type-union-access at 5:25" "$(grep -F "w6.cpp:5:25: " <<<"$out_w6" | grep -cF "[cppcoreguidelines-pro-type-union-access]")" 1
assert_eq "cppcoreguidelines-pro-bounds-pointer-arithmetic at 6:34" "$(grep -F "w6.cpp:6:34: " <<<"$out_w6" | grep -cF "[cppcoreguidelines-pro-bounds-pointer-arithmetic]")" 1
assert_eq "cppcoreguidelines-pro-bounds-pointer-arithmetic at 6:39" "$(grep -F "w6.cpp:6:39: " <<<"$out_w6" | grep -cF "[cppcoreguidelines-pro-bounds-pointer-arithmetic]")" 1
assert_eq "cppcoreguidelines-pro-bounds-pointer-arithmetic at 6:51" "$(grep -F "w6.cpp:6:51: " <<<"$out_w6" | grep -cF "[cppcoreguidelines-pro-bounds-pointer-arithmetic]")" 1
assert_eq "cppcoreguidelines-pro-bounds-array-to-pointer-decay at 8:36" "$(grep -F "w6.cpp:8:36: " <<<"$out_w6" | grep -cF "[cppcoreguidelines-pro-bounds-array-to-pointer-decay]")" 1
assert_eq "cppcoreguidelines-pro-bounds-constant-array-index at 8:51" "$(grep -F "w6.cpp:8:51: " <<<"$out_w6" | grep -cF "[cppcoreguidelines-pro-bounds-constant-array-index]")" 1
assert_eq "hicpp-signed-bitwise at 9:39" "$(grep -F "w6.cpp:9:39: " <<<"$out_w6" | grep -cF "[hicpp-signed-bitwise]")" 1
assert_eq "hicpp-signed-bitwise at 9:54" "$(grep -F "w6.cpp:9:54: " <<<"$out_w6" | grep -cF "[hicpp-signed-bitwise]")" 1
assert_eq "hicpp-signed-bitwise at 9:60" "$(grep -F "w6.cpp:9:60: " <<<"$out_w6" | grep -cF "[hicpp-signed-bitwise]")" 1
assert_eq "hicpp-signed-bitwise at 9:71" "$(grep -F "w6.cpp:9:71: " <<<"$out_w6" | grep -cF "[hicpp-signed-bitwise]")" 1
assert_eq "hicpp-exception-baseclass at 11:19" "$(grep -F "w6.cpp:11:19: " <<<"$out_w6" | grep -cF "[hicpp-exception-baseclass]")" 1
assert_eq "hicpp-exception-baseclass at 12:20" "$(grep -F "w6.cpp:12:20: " <<<"$out_w6" | grep -cF "[hicpp-exception-baseclass]")" 1
assert_eq "cppcoreguidelines-pro-type-static-cast-downcast at 13:30" "$(grep -F "w6.cpp:13:30: " <<<"$out_w6" | grep -cF "[cppcoreguidelines-pro-type-static-cast-downcast]")" 1
assert_eq "performance-move-constructor-init at 18:33" "$(grep -F "w6.cpp:18:33: " <<<"$out_w6" | grep -cF "[performance-move-constructor-init]")" 1
assert_eq "cppcoreguidelines-pro-type-member-init at 19:43" "$(grep -F "w6.cpp:19:43: " <<<"$out_w6" | grep -cF "[cppcoreguidelines-pro-type-member-init]")" 1
assert_eq "modernize-use-default-member-init at 20:19" "$(grep -F "w6.cpp:20:19: " <<<"$out_w6" | grep -cF "[modernize-use-default-member-init]")" 1
assert_eq "modernize-use-default-member-init at 20:26" "$(grep -F "w6.cpp:20:26: " <<<"$out_w6" | grep -cF "[modernize-use-default-member-init]")" 1
assert_eq "readability-redundant-member-init at 21:29" "$(grep -F "w6.cpp:21:29: " <<<"$out_w6" | grep -cF "[readability-redundant-member-init]")" 1
assert_eq "portability-std-allocator-const at 9:1" "$(grep -F "w6tok.cpp:9:1: " <<<"$out_w6t" | grep -cF "[portability-std-allocator-const]")" 1
assert_eq "concurrency-mt-unsafe at 10:28" "$(grep -F "w6tok.cpp:10:28: " <<<"$out_w6t" | grep -cF "[concurrency-mt-unsafe]")" 1
assert_eq "concurrency-mt-unsafe at 10:47" "$(grep -F "w6tok.cpp:10:47: " <<<"$out_w6t" | grep -cF "[concurrency-mt-unsafe]")" 1
assert_eq "concurrency-mt-unsafe at 10:55" "$(grep -F "w6tok.cpp:10:55: " <<<"$out_w6t" | grep -cF "[concurrency-mt-unsafe]")" 1
assert_eq "concurrency-mt-unsafe at 10:68" "$(grep -F "w6tok.cpp:10:68: " <<<"$out_w6t" | grep -cF "[concurrency-mt-unsafe]")" 1
assert_eq "concurrency-thread-canceltype-asynchronous at 11:13" "$(grep -F "w6tok.cpp:11:13: " <<<"$out_w6t" | grep -cF "[concurrency-thread-canceltype-asynchronous]")" 1
assert_eq "readability-static-definition-in-anonymous-namespace at 12:24" "$(grep -F "w6tok.cpp:12:24: " <<<"$out_w6t" | grep -cF "[readability-static-definition-in-anonymous-namespace]")" 1
assert_eq "readability-static-definition-in-anonymous-namespace at 12:40" "$(grep -F "w6tok.cpp:12:40: " <<<"$out_w6t" | grep -cF "[readability-static-definition-in-anonymous-namespace]")" 1
out_w6n=$("$BIN" --semantic "--checks=-*,cppcoreguidelines-slicing,bugprone-signed-char-misuse,modernize-return-braced-init-list,cppcoreguidelines-pro-bounds-pointer-arithmetic" "$TMP/w6ns.cpp" -- -std=c++17 2>&1 || true)
assert_not_contains "base member call is not slicing" "$out_w6n" "[cppcoreguidelines-slicing]"
assert_not_contains "returning a variable is not braced init" "$out_w6n" "[modernize-return-braced-init-list]"
assert_eq "signed char: the store, not the comparison" "$(grep -cF "[bugprone-signed-char-misuse]" <<<"$out_w6n")" 1
assert_contains "code in a namespace is checked, loop conditions too" "$out_w6n" "w6ns.cpp:8:"

echo ""
echo "=== 21. Wave 7 checks (positions taken from clang-tidy 23) ==="
cat > "$TMP/w7a.cpp" <<'W7'
#include <cstdlib>
#include <csetjmp>
#include <cstdio>
#include <string>
#pragma once
jmp_buf jb;
void sj() { if (setjmp(jb)) longjmp(jb, 1); }
void var(int n, ...) {}
void cmd() { system("ls"); popen("ls", "r"); }
void rnd() { int x = rand(); std::srand(0); }
void fl() { for (float f = 0; f < 1; f += 0.1f) {} }
namespace std { int injected; }
void as() { asm("nop"); }
enum E1 { A1 = 1, B1, C1 };
enum E2 { A2 = 1, B2 = 2, C2 };
enum E3 { A3, B3, C3 };
int math(int a, int b, int c) { return a + b * c; }
int math2(int a, int b, int c) { return (a << 2) | b & c; }
void nest(int a, int b) { if (a) { if (b) { rnd(); } } }
void ielse(int a) { if (a) { rnd(); } else rnd(); }
int par(int a) { int r = ((a)); if ((a == 1)) r = (5); return (r); }
int arr[] = {
  1,
  2
};
enum E4 {
  A4,
  B4
};
#if defined(FOO)
#elif !defined(BAR)
#endif
int assign_in(int a, int b) { while ((a = b)) return 1; return 0; }
auto lam = [] () { return 1; };
float ff; double dd; long double ld;
W7
out_w7a=$("$BIN" --semantic "--checks=-*,bugprone-command-processor,bugprone-float-loop-counter,bugprone-random-generator-seed,bugprone-std-namespace-modification,cppcoreguidelines-use-enum-class,google-runtime-float,misc-predictable-rand,modernize-avoid-setjmp-longjmp,modernize-avoid-variadic-functions,portability-avoid-pragma-once,portability-no-assembler,readability-enum-initial-value,readability-inconsistent-ifelse-braces,readability-math-missing-parentheses,readability-redundant-lambda-parameter-list,readability-redundant-nested-if,readability-redundant-parentheses,readability-trailing-comma,readability-use-concise-preprocessor-directives" "$TMP/w7a.cpp" -- -std=c++20 2>&1 || true)
assert_eq "portability-avoid-pragma-once at a:5:1" "$(grep -F "w7a.cpp:5:1: " <<<"$out_w7a" | grep -cF "[portability-avoid-pragma-once]")" 1
assert_eq "modernize-avoid-setjmp-longjmp at a:7:17" "$(grep -F "w7a.cpp:7:17: " <<<"$out_w7a" | grep -cF "[modernize-avoid-setjmp-longjmp]")" 1
assert_eq "modernize-avoid-setjmp-longjmp at a:7:29" "$(grep -F "w7a.cpp:7:29: " <<<"$out_w7a" | grep -cF "[modernize-avoid-setjmp-longjmp]")" 1
assert_eq "modernize-avoid-variadic-functions at a:8:6" "$(grep -F "w7a.cpp:8:6: " <<<"$out_w7a" | grep -cF "[modernize-avoid-variadic-functions]")" 1
assert_eq "bugprone-command-processor at a:9:14" "$(grep -F "w7a.cpp:9:14: " <<<"$out_w7a" | grep -cF "[bugprone-command-processor]")" 1
assert_eq "bugprone-command-processor at a:9:28" "$(grep -F "w7a.cpp:9:28: " <<<"$out_w7a" | grep -cF "[bugprone-command-processor]")" 1
assert_eq "misc-predictable-rand at a:10:22" "$(grep -F "w7a.cpp:10:22: " <<<"$out_w7a" | grep -cF "[misc-predictable-rand]")" 1
assert_eq "bugprone-random-generator-seed at a:10:30" "$(grep -F "w7a.cpp:10:30: " <<<"$out_w7a" | grep -cF "[bugprone-random-generator-seed]")" 1
assert_eq "bugprone-float-loop-counter at a:11:38" "$(grep -F "w7a.cpp:11:38: " <<<"$out_w7a" | grep -cF "[bugprone-float-loop-counter]")" 1
assert_eq "bugprone-std-namespace-modification at a:12:21" "$(grep -F "w7a.cpp:12:21: " <<<"$out_w7a" | grep -cF "[bugprone-std-namespace-modification]")" 1
assert_eq "portability-no-assembler at a:13:13" "$(grep -F "w7a.cpp:13:13: " <<<"$out_w7a" | grep -cF "[portability-no-assembler]")" 1
assert_eq "cppcoreguidelines-use-enum-class at a:14:6" "$(grep -F "w7a.cpp:14:6: " <<<"$out_w7a" | grep -cF "[cppcoreguidelines-use-enum-class]")" 1
assert_eq "readability-enum-initial-value at a:15:1" "$(grep -F "w7a.cpp:15:1: " <<<"$out_w7a" | grep -cF "[readability-enum-initial-value]")" 1
assert_eq "cppcoreguidelines-use-enum-class at a:15:6" "$(grep -F "w7a.cpp:15:6: " <<<"$out_w7a" | grep -cF "[cppcoreguidelines-use-enum-class]")" 1
assert_eq "cppcoreguidelines-use-enum-class at a:16:6" "$(grep -F "w7a.cpp:16:6: " <<<"$out_w7a" | grep -cF "[cppcoreguidelines-use-enum-class]")" 1
assert_eq "readability-math-missing-parentheses at a:17:44" "$(grep -F "w7a.cpp:17:44: " <<<"$out_w7a" | grep -cF "[readability-math-missing-parentheses]")" 1
assert_eq "readability-math-missing-parentheses at a:18:52" "$(grep -F "w7a.cpp:18:52: " <<<"$out_w7a" | grep -cF "[readability-math-missing-parentheses]")" 1
assert_eq "readability-redundant-nested-if at a:19:27" "$(grep -F "w7a.cpp:19:27: " <<<"$out_w7a" | grep -cF "[readability-redundant-nested-if]")" 1
assert_eq "readability-inconsistent-ifelse-braces at a:20:43" "$(grep -F "w7a.cpp:20:43: " <<<"$out_w7a" | grep -cF "[readability-inconsistent-ifelse-braces]")" 1
assert_eq "readability-redundant-parentheses at a:21:26" "$(grep -F "w7a.cpp:21:26: " <<<"$out_w7a" | grep -cF "[readability-redundant-parentheses]")" 1
assert_eq "readability-redundant-parentheses at a:21:27" "$(grep -F "w7a.cpp:21:27: " <<<"$out_w7a" | grep -cF "[readability-redundant-parentheses]")" 1
assert_eq "readability-redundant-parentheses at a:21:51" "$(grep -F "w7a.cpp:21:51: " <<<"$out_w7a" | grep -cF "[readability-redundant-parentheses]")" 1
assert_eq "readability-redundant-parentheses at a:21:63" "$(grep -F "w7a.cpp:21:63: " <<<"$out_w7a" | grep -cF "[readability-redundant-parentheses]")" 1
assert_eq "readability-trailing-comma at a:24:4" "$(grep -F "w7a.cpp:24:4: " <<<"$out_w7a" | grep -cF "[readability-trailing-comma]")" 1
assert_eq "cppcoreguidelines-use-enum-class at a:26:6" "$(grep -F "w7a.cpp:26:6: " <<<"$out_w7a" | grep -cF "[cppcoreguidelines-use-enum-class]")" 1
assert_eq "readability-trailing-comma at a:28:5" "$(grep -F "w7a.cpp:28:5: " <<<"$out_w7a" | grep -cF "[readability-trailing-comma]")" 1
assert_eq "readability-use-concise-preprocessor-directives at a:30:2" "$(grep -F "w7a.cpp:30:2: " <<<"$out_w7a" | grep -cF "[readability-use-concise-preprocessor-directives]")" 1
assert_eq "readability-redundant-lambda-parameter-list at a:34:15" "$(grep -F "w7a.cpp:34:15: " <<<"$out_w7a" | grep -cF "[readability-redundant-lambda-parameter-list]")" 1
assert_eq "google-runtime-float at a:35:22" "$(grep -F "w7a.cpp:35:22: " <<<"$out_w7a" | grep -cF "[google-runtime-float]")" 1
cat > "$TMP/w7b.cpp" <<'W7'
#include <memory>
#include <string>
#include <iostream>
#include <algorithm>
#include <vector>
struct B1 { int x; }; struct B2 { int y; }; struct MI : B1, B2 {};
struct Base { void hide() {} virtual void vf() {} };
struct Der : Base { void hide() {} private: void vf() override {} };
struct Ex { Ex() {} Ex(const Ex &) {} };
void thr() { throw Ex(); }
struct Glob { Glob() { throw 1; } };
Glob g;
struct Point { int x, y; };
Point pt = {1, 2};
struct R { void reset(int * = nullptr) {} };
void sp(std::unique_ptr<R> p) { p.reset(); p->reset(); }
void chr(std::ostream &os, signed char c, unsigned char u) { os << c << u; }
void sv(std::string s) { s.find("a"); s += "b"; s.rfind("c"); s.starts_with("d"); }
void end(std::vector<int> &v) { if (std::find(v.begin(), v.end(), 1)!= v.begin()) {} int *p; auto it = std::find(v.begin(), v.end(), 2); int q = *std::find(v.begin(), v.end(), 3); }
bool cmp(int a, unsigned b) { return a < b; }
struct Lock { Lock(int) {} ~Lock() {} };
void raii() { Lock(1); }
void decl(); void decl();
typedef int *IP; void mp(const IP p) {}
int sh(int x) { return x; }
struct S { operator bool() const { return true; } S(int) {} };
W7
out_w7b=$("$BIN" --semantic "--checks=-*,bugprone-derived-method-shadowing-base-method,misc-explicit-constructor,misc-misplaced-const,misc-multiple-inheritance,misc-override-with-different-visibility,modernize-use-integer-sign-comparison,performance-prefer-single-char-overloads,readability-redundant-declaration" "$TMP/w7b.cpp" -- -std=c++20 2>&1 || true)
assert_eq "misc-multiple-inheritance at b:6:45" "$(grep -F "w7b.cpp:6:45: " <<<"$out_w7b" | grep -cF "[misc-multiple-inheritance]")" 1
assert_eq "bugprone-derived-method-shadowing-base-method at b:8:21" "$(grep -F "w7b.cpp:8:21: " <<<"$out_w7b" | grep -cF "[bugprone-derived-method-shadowing-base-method]")" 1
assert_eq "misc-override-with-different-visibility at b:8:50" "$(grep -F "w7b.cpp:8:50: " <<<"$out_w7b" | grep -cF "[misc-override-with-different-visibility]")" 1
assert_eq "performance-prefer-single-char-overloads at b:18:33" "$(grep -F "w7b.cpp:18:33: " <<<"$out_w7b" | grep -cF "[performance-prefer-single-char-overloads]")" 1
assert_eq "performance-prefer-single-char-overloads at b:18:57" "$(grep -F "w7b.cpp:18:57: " <<<"$out_w7b" | grep -cF "[performance-prefer-single-char-overloads]")" 1
assert_eq "performance-prefer-single-char-overloads at b:18:77" "$(grep -F "w7b.cpp:18:77: " <<<"$out_w7b" | grep -cF "[performance-prefer-single-char-overloads]")" 1
assert_eq "modernize-use-integer-sign-comparison at b:20:38" "$(grep -F "w7b.cpp:20:38: " <<<"$out_w7b" | grep -cF "[modernize-use-integer-sign-comparison]")" 1
assert_eq "misc-explicit-constructor at b:21:15" "$(grep -F "w7b.cpp:21:15: " <<<"$out_w7b" | grep -cF "[misc-explicit-constructor]")" 1
assert_eq "readability-redundant-declaration at b:23:19" "$(grep -F "w7b.cpp:23:19: " <<<"$out_w7b" | grep -cF "[readability-redundant-declaration]")" 1
assert_eq "misc-misplaced-const at b:24:35" "$(grep -F "w7b.cpp:24:35: " <<<"$out_w7b" | grep -cF "[misc-misplaced-const]")" 1
assert_eq "misc-explicit-constructor at b:26:12" "$(grep -F "w7b.cpp:26:12: " <<<"$out_w7b" | grep -cF "[misc-explicit-constructor]")" 1
assert_eq "misc-explicit-constructor at b:26:51" "$(grep -F "w7b.cpp:26:51: " <<<"$out_w7b" | grep -cF "[misc-explicit-constructor]")" 1
cat > "$TMP/w7c.cpp" <<'W7'
struct Lock { Lock(int) {} ~Lock() {} };
void raii() { Lock(1); int after = 0; (void)after; }
int twice(int v); int twice(int v);
int ab(int ab, int n) { int x = 0; for (int i = 0; i < ab; ++i) {} try {} catch (int e) {} return x + n; }
auto ok() -> int { return 0; }
void nothing() {}
int *ptrfn(int value) { return nullptr; }
struct Sz { int size() const { return 1; } Sz() {} operator int() const { return 0; } };
W7
out_w7c=$("$BIN" --semantic "--checks=-*,bugprone-unused-raii,misc-explicit-constructor,modernize-use-trailing-return-type,readability-identifier-length,readability-redundant-declaration" "$TMP/w7c.cpp" -- -std=c++20 2>&1 || true)
assert_eq "misc-explicit-constructor at c:1:15" "$(grep -F "w7c.cpp:1:15: " <<<"$out_w7c" | grep -cF "[misc-explicit-constructor]")" 1
assert_eq "bugprone-unused-raii at c:2:15" "$(grep -F "w7c.cpp:2:15: " <<<"$out_w7c" | grep -cF "[bugprone-unused-raii]")" 1
assert_eq "modernize-use-trailing-return-type at c:3:5" "$(grep -F "w7c.cpp:3:5: " <<<"$out_w7c" | grep -cF "[modernize-use-trailing-return-type]")" 1
assert_eq "readability-redundant-declaration at c:3:23" "$(grep -F "w7c.cpp:3:23: " <<<"$out_w7c" | grep -cF "[readability-redundant-declaration]")" 1
assert_eq "modernize-use-trailing-return-type at c:4:5" "$(grep -F "w7c.cpp:4:5: " <<<"$out_w7c" | grep -cF "[modernize-use-trailing-return-type]")" 1
assert_eq "readability-identifier-length at c:4:12" "$(grep -F "w7c.cpp:4:12: " <<<"$out_w7c" | grep -cF "[readability-identifier-length]")" 1
assert_eq "readability-identifier-length at c:4:29" "$(grep -F "w7c.cpp:4:29: " <<<"$out_w7c" | grep -cF "[readability-identifier-length]")" 1
assert_eq "modernize-use-trailing-return-type at c:7:6" "$(grep -F "w7c.cpp:7:6: " <<<"$out_w7c" | grep -cF "[modernize-use-trailing-return-type]")" 1
assert_eq "modernize-use-trailing-return-type at c:8:17" "$(grep -F "w7c.cpp:8:17: " <<<"$out_w7c" | grep -cF "[modernize-use-trailing-return-type]")" 1
assert_eq "misc-explicit-constructor at c:8:52" "$(grep -F "w7c.cpp:8:52: " <<<"$out_w7c" | grep -cF "[misc-explicit-constructor]")" 1
out_w7n=$("$BIN" --checks='-*,cert-env33-c' "$TMP/w7a.cpp" 2>&1 || true)
assert_contains "a check keeps its own name when asked by it" "$out_w7n" "[cert-env33-c]"

echo ""
echo "=== 22. Wave 8 checks (positions taken from clang-tidy 23) ==="
cat > "$TMP/w8a.cpp" <<'W8'
#include <fcntl.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdlib.h>
void fds(sockaddr *a, socklen_t *l, int *p) {
  open("f", O_RDONLY);
  openat(0, "f", O_RDONLY);
  open64("f", O_RDONLY);
  open("f", O_RDONLY | O_CLOEXEC);
  fopen("f", "r");
  fopen("f", "re");
  socket(1, SOCK_STREAM, 0);
  accept(0, a, l);
  accept4(0, a, l, SOCK_NONBLOCK);
  creat("f", 0);
  dup(0);
  epoll_create(1);
  epoll_create1(0);
  inotify_init();
  inotify_init1(IN_NONBLOCK);
  memfd_create("n", 0);
  pipe(p);
  pipe2(p, O_NONBLOCK);
}
namespace ns {
int inner;
}
namespace other {
int x;
int y;
int z;
int w;
int v;
int u;
int t;
int s;
int r;
int q;
int o;
}
W8
out_w8a=$("$BIN" --semantic "--checks=-*,android-cloexec-accept,android-cloexec-creat,android-cloexec-dup,android-cloexec-epoll-create,android-cloexec-epoll-create1,android-cloexec-fopen,android-cloexec-inotify-init,android-cloexec-memfd-create,android-cloexec-open,android-cloexec-pipe,android-cloexec-pipe2,llvm-namespace-comment" "$TMP/w8a.cpp" -- -std=c++20 -D_GNU_SOURCE -D_LARGEFILE64_SOURCE 2>&1 || true)
assert_eq "android-cloexec-open at a:10:21" "$(grep -F "w8a.cpp:10:21: " <<<"$out_w8a" | grep -F "[android-cloexec-open]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-open at a:11:26" "$(grep -F "w8a.cpp:11:26: " <<<"$out_w8a" | grep -F "[android-cloexec-open]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-open at a:12:23" "$(grep -F "w8a.cpp:12:23: " <<<"$out_w8a" | grep -F "[android-cloexec-open]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-fopen at a:14:14" "$(grep -F "w8a.cpp:14:14: " <<<"$out_w8a" | grep -F "[android-cloexec-fopen]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-accept at a:17:3" "$(grep -F "w8a.cpp:17:3: " <<<"$out_w8a" | grep -F "[android-cloexec-accept]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-creat at a:19:3" "$(grep -F "w8a.cpp:19:3: " <<<"$out_w8a" | grep -F "[android-cloexec-creat]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-dup at a:20:3" "$(grep -F "w8a.cpp:20:3: " <<<"$out_w8a" | grep -F "[android-cloexec-dup]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-epoll-create at a:21:3" "$(grep -F "w8a.cpp:21:3: " <<<"$out_w8a" | grep -F "[android-cloexec-epoll-create]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-epoll-create1 at a:22:18" "$(grep -F "w8a.cpp:22:18: " <<<"$out_w8a" | grep -F "[android-cloexec-epoll-create1]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-inotify-init at a:23:3" "$(grep -F "w8a.cpp:23:3: " <<<"$out_w8a" | grep -F "[android-cloexec-inotify-init]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-memfd-create at a:25:22" "$(grep -F "w8a.cpp:25:22: " <<<"$out_w8a" | grep -F "[android-cloexec-memfd-create]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-pipe at a:26:3" "$(grep -F "w8a.cpp:26:3: " <<<"$out_w8a" | grep -F "[android-cloexec-pipe]" | head -1 | wc -l)" 1
assert_eq "android-cloexec-pipe2 at a:27:22" "$(grep -F "w8a.cpp:27:22: " <<<"$out_w8a" | grep -F "[android-cloexec-pipe2]" | head -1 | wc -l)" 1
assert_eq "llvm-namespace-comment at a:31:1" "$(grep -F "w8a.cpp:31:1: " <<<"$out_w8a" | grep -F "[llvm-namespace-comment]" | head -1 | wc -l)" 1
assert_eq "llvm-namespace-comment at a:44:1" "$(grep -F "w8a.cpp:44:1: " <<<"$out_w8a" | grep -F "[llvm-namespace-comment]" | head -1 | wc -l)" 1
cat > "$TMP/w8b.cpp" <<'W8'
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <algorithm>
#include <cstring>
#include <new>
void take(std::string);
void uam(std::string a, std::string b, std::string c, bool k) {
  take(std::move(a));
  a.size();
  take(std::move(b));
  b = "x";
  b.size();
  if (k) { take(std::move(c)); return; }
  c.size();
}
struct Base { Base() {} Base(const Base &) {} };
struct D : Base { D(const D &o) {} };
struct Mut { int n; Mut(Mut &o) : n(o.n) { o.n = 0; } };
struct Thr { Thr() {} Thr(const Thr &) noexcept(false) { throw 1; } };
struct Glob { Glob() { throw 1; } };
Glob g;
enum E { A = 1, B = 2 };
bool nz(E e) { return static_cast<bool>(e); }
int szc(std::vector<int> v) { return sizeof(v); }
struct NT { std::string s; };
void um(NT *d, const NT *s) { memcpy(d, s, sizeof(NT)); memset(d, 0, sizeof(NT)); }
template <class T, class = std::enable_if<true>> void eif(T) {}
int trivial(int v) { switch (v) { case 0: return 1; default: return 0; } }
void decl(int alpha, int beta);
void decl(int first, int second) {}
struct Pt { int x, y; };
Pt pt = {1, 2};
void rng(std::vector<int> &v) { std::sort(v.begin(), v.end()); std::find(v.begin(), v.end(), 1); }
struct Dt { ~Dt(); int i; };
Dt::~Dt() = default;
template <class T> struct TV { virtual void f() {} };
struct Op { Op operator+(const Op &) const { return *this; } };
struct VI : virtual Base {};
void dflt(int a = 1) {}
void two(int *p, int *q) {}
void mn() { two(new int, new int); }
W8
out_w8b=$("$BIN" --semantic "--checks=-*,bugprone-copy-constructor-mutates-argument,bugprone-incorrect-enable-if,bugprone-non-zero-enum-to-bool-conversion,bugprone-sizeof-container,bugprone-throwing-static-initialization,bugprone-undefined-memory-manipulation,bugprone-use-after-move,fuchsia-default-arguments-declarations,fuchsia-overloaded-operator,fuchsia-statically-constructed-objects,fuchsia-virtual-inheritance,modernize-use-ranges,performance-trivially-destructible,readability-inconsistent-declaration-parameter-name,readability-trivial-switch" "$TMP/w8b.cpp" -- -std=c++23 -D_GNU_SOURCE -D_LARGEFILE64_SOURCE 2>&1 || true)
assert_eq "bugprone-use-after-move at b:11:3" "$(grep -F "w8b.cpp:11:3: " <<<"$out_w8b" | grep -F "[bugprone-use-after-move]" | head -1 | wc -l)" 1
assert_eq "bugprone-copy-constructor-mutates-argument at b:20:44" "$(grep -F "w8b.cpp:20:44: " <<<"$out_w8b" | grep -F "[bugprone-copy-constructor-mutates-argument]" | head -1 | wc -l)" 1
assert_eq "fuchsia-statically-constructed-objects at b:23:1" "$(grep -F "w8b.cpp:23:1: " <<<"$out_w8b" | grep -F "[fuchsia-statically-constructed-objects]" | head -1 | wc -l)" 1
assert_eq "bugprone-throwing-static-initialization at b:23:6" "$(grep -F "w8b.cpp:23:6: " <<<"$out_w8b" | grep -F "[bugprone-throwing-static-initialization]" | head -1 | wc -l)" 1
assert_eq "bugprone-non-zero-enum-to-bool-conversion at b:25:41" "$(grep -F "w8b.cpp:25:41: " <<<"$out_w8b" | grep -F "[bugprone-non-zero-enum-to-bool-conversion]" | head -1 | wc -l)" 1
assert_eq "bugprone-sizeof-container at b:26:38" "$(grep -F "w8b.cpp:26:38: " <<<"$out_w8b" | grep -F "[bugprone-sizeof-container]" | head -1 | wc -l)" 1
assert_eq "bugprone-undefined-memory-manipulation at b:28:31" "$(grep -F "w8b.cpp:28:31: " <<<"$out_w8b" | grep -F "[bugprone-undefined-memory-manipulation]" | head -1 | wc -l)" 1
assert_eq "bugprone-undefined-memory-manipulation at b:28:31" "$(grep -F "w8b.cpp:28:31: " <<<"$out_w8b" | grep -F "[bugprone-undefined-memory-manipulation]" | head -1 | wc -l)" 1
assert_eq "bugprone-undefined-memory-manipulation at b:28:57" "$(grep -F "w8b.cpp:28:57: " <<<"$out_w8b" | grep -F "[bugprone-undefined-memory-manipulation]" | head -1 | wc -l)" 1
assert_eq "bugprone-incorrect-enable-if at b:29:20" "$(grep -F "w8b.cpp:29:20: " <<<"$out_w8b" | grep -F "[bugprone-incorrect-enable-if]" | head -1 | wc -l)" 1
assert_eq "readability-trivial-switch at b:30:22" "$(grep -F "w8b.cpp:30:22: " <<<"$out_w8b" | grep -F "[readability-trivial-switch]" | head -1 | wc -l)" 1
assert_eq "readability-inconsistent-declaration-parameter-name at b:31:6" "$(grep -F "w8b.cpp:31:6: " <<<"$out_w8b" | grep -F "[readability-inconsistent-declaration-parameter-name]" | head -1 | wc -l)" 1
assert_eq "modernize-use-ranges at b:35:33" "$(grep -F "w8b.cpp:35:33: " <<<"$out_w8b" | grep -F "[modernize-use-ranges]" | head -1 | wc -l)" 1
assert_eq "modernize-use-ranges at b:35:64" "$(grep -F "w8b.cpp:35:64: " <<<"$out_w8b" | grep -F "[modernize-use-ranges]" | head -1 | wc -l)" 1
assert_eq "performance-trivially-destructible at b:36:13" "$(grep -F "w8b.cpp:36:13: " <<<"$out_w8b" | grep -F "[performance-trivially-destructible]" | head -1 | wc -l)" 1
assert_eq "fuchsia-overloaded-operator at b:39:13" "$(grep -F "w8b.cpp:39:13: " <<<"$out_w8b" | grep -F "[fuchsia-overloaded-operator]" | head -1 | wc -l)" 1
assert_eq "fuchsia-virtual-inheritance at b:40:1" "$(grep -F "w8b.cpp:40:1: " <<<"$out_w8b" | grep -F "[fuchsia-virtual-inheritance]" | head -1 | wc -l)" 1
assert_eq "fuchsia-default-arguments-declarations at b:41:11" "$(grep -F "w8b.cpp:41:11: " <<<"$out_w8b" | grep -F "[fuchsia-default-arguments-declarations]" | head -1 | wc -l)" 1
cat > "$TMP/w8c.cpp" <<'W8'
#include <mutex>
#include <condition_variable>
#include <coroutine>
#include <threads.h>
int cc(int a, int b) {
  int r = 0;
  for (int i = 0; i < a; ++i) {
    if (i && b) {
      while (r < b) {
        if (r) { if (a) { if (b) { r++; } else if (a > 1) { r--; } else { r = 0; } } }
        switch (a) { case 1: break; default: break; }
      }
    }
  }
  if (a) { if (b) { if (r) { if (a > b) { r = 1; } } } }
  return r;
}
void w(cnd_t *c, mtx_t *m, int r) { if (r) { cnd_wait(c, m); } int k; while (r) { cnd_wait(c, m); } }
void w2(std::condition_variable &cv, std::unique_lock<std::mutex> &l, int r) { if (r) { cv.wait(l); } }
struct Task { struct promise_type { Task get_return_object() { return {}; } std::suspend_never initial_suspend() { return {}; } std::suspend_never final_suspend() noexcept { return {}; } void return_void() {} void unhandled_exception() {} }; };
Task co(const int &x) { std::mutex m; std::lock_guard<std::mutex> g(m); co_await std::suspend_never{}; }
W8
out_w8c=$("$BIN" --semantic "--checks=-*,cppcoreguidelines-avoid-reference-coroutine-parameters,cppcoreguidelines-no-suspend-with-lock,readability-function-cognitive-complexity" "$TMP/w8c.cpp" -- -std=c++20 -D_GNU_SOURCE -D_LARGEFILE64_SOURCE 2>&1 || true)
assert_eq "readability-function-cognitive-complexity at c:5:5" "$(grep -F "w8c.cpp:5:5: " <<<"$out_w8c" | grep -F "[readability-function-cognitive-complexity]" | head -1 | wc -l)" 1
assert_eq "cppcoreguidelines-avoid-reference-coroutine-parameters at c:21:9" "$(grep -F "w8c.cpp:21:9: " <<<"$out_w8c" | grep -F "[cppcoreguidelines-avoid-reference-coroutine-parameters]" | head -1 | wc -l)" 1
assert_eq "cppcoreguidelines-no-suspend-with-lock at c:21:73" "$(grep -F "w8c.cpp:21:73: " <<<"$out_w8c" | grep -F "[cppcoreguidelines-no-suspend-with-lock]" | head -1 | wc -l)" 1
printf 'void f(int n) { for (int i = 0; i < n; i++) {} }\n' > "$TMP/w8n.cpp"
out_w8n=$("$BIN" --checks='-*,fuchsia-default-arguments-declarations' "$TMP/w8n.cpp" 2>&1 || true)
assert_not_contains "a for initializer is no default argument" "$out_w8n" "[fuchsia-default-arguments-declarations]"

echo ""
echo "=== 23. Wave 9 checks (positions from the token stream) ==="
cat > "$TMP/w9a.cpp" <<'W9'
void ok() noexcept { try { throw 42; } catch (...) {} }
void bad() noexcept { throw 42; }
void plain() { throw 42; }
struct S { ~S() noexcept { throw 42; } };
void nested() noexcept { if (true) { throw 1; } }
void bp(bool *p, const bool *q, bool const *r) { bool v; bool &ref = v; (void)p; (void)q; (void)r; (void)ref; }
bool flag; bool *arr[2];
W9
out_w9=$("$BIN" --fast "--checks=-*,bugprone-exception-escape,cppcoreguidelines-avoid-const-bool-pointers" "$TMP/w9a.cpp" 2>&1 || true)
assert_eq "exception-escape at 2:23" "$(grep -F "w9a.cpp:2:23: " <<<"$out_w9" | grep -F "[bugprone-exception-escape]" | head -1 | wc -l)" 1
assert_eq "exception-escape in destructor at 4:28" "$(grep -F "w9a.cpp:4:28: " <<<"$out_w9" | grep -F "[bugprone-exception-escape]" | head -1 | wc -l)" 1
assert_eq "exception-escape nested at 5:38" "$(grep -F "w9a.cpp:5:38: " <<<"$out_w9" | grep -F "[bugprone-exception-escape]" | head -1 | wc -l)" 1
assert_not_contains "throw in try is fine" "$out_w9" "w9a.cpp:1:"
assert_not_contains "throw outside noexcept is fine" "$out_w9" "w9a.cpp:3:"
assert_eq "pointer to bool at 6:9" "$(grep -F "w9a.cpp:6:9: " <<<"$out_w9" | grep -F "[cppcoreguidelines-avoid-const-bool-pointers]" | head -1 | wc -l)" 1
assert_eq "pointer to const bool at 6:24" "$(grep -F "w9a.cpp:6:24: " <<<"$out_w9" | grep -F "[cppcoreguidelines-avoid-const-bool-pointers]" | head -1 | wc -l)" 1
assert_eq "bool const pointer at 6:33" "$(grep -F "w9a.cpp:6:33: " <<<"$out_w9" | grep -F "[cppcoreguidelines-avoid-const-bool-pointers]" | head -1 | wc -l)" 1
assert_eq "array of bool pointers at 7:12" "$(grep -F "w9a.cpp:7:12: " <<<"$out_w9" | grep -F "[cppcoreguidelines-avoid-const-bool-pointers]" | head -1 | wc -l)" 1
assert_not_contains "plain bool and bool reference are fine" "$out_w9" "w9a.cpp:6:50:"
assert_not_contains "plain bool global is fine" "$out_w9" "w9a.cpp:7:1:"
for chk in bugprone-exception-escape cppcoreguidelines-avoid-const-bool-pointers; do
  assert_contains "wave9 list-checks $chk" "$("$BIN" --list-checks --checks="-*,${chk}")" "$chk"
done

echo ""
echo "=== 24. Wave 10 checks (positions from the token stream) ==="
cat > "$TMP/w10a.cpp" <<'W10'
#define USE_FOO 1
#if defined(USE_FOO)
int a;
#endif
#if USE_FOO
int b;
#endif
#define BAR 2
#if BAR
int c;
#endif
#define EMPTY
#if defined(EMPTY)
int d;
#endif
void f() {
  char buf[100];
  sprintf(buf, "%s", "x");
  sprintf(buf, "%.99s", "x");
  sprintf(buf, "%99s", "x");
  scanf("%s", &buf);
  scanf("%99s", &buf);
  printf("%d", 1);
}
int arr[12] = {0};
int b2[5] = {0};
int c2[3] = {0, 0};
char deduced[] = {0};
#pragma comment(lib, "some_lib")
#pragma once
template <typename T> struct V {
  virtual ~V() = default;
  virtual void unused() {}
  void plain() {}
};
template <typename T> struct W { void plain() {} };
enum class E : unsigned char { Red, Green };
int get(E e) { return static_cast<unsigned char>(E::Red); }
int get2(E e) { return static_cast<int>(e); }
W10
out_w10=$("$BIN" --fast "--checks=-*,bugprone-macro-condition,bugprone-unsafe-format-string,readability-redundant-zero-initializer,portability-template-virtual-member-function,portability-avoid-pragma-comment,modernize-use-to-underlying" "$TMP/w10a.cpp" -- -std=c++23 2>&1 || true)
assert_eq "macro-condition at 5:2" "$(grep -F "w10a.cpp:5:2: " <<<"$out_w10" | grep -F "[bugprone-macro-condition]" | head -1 | wc -l)" 1
assert_not_contains "value-only and empty macros are fine" "$out_w10" "w10a.cpp:9:"
assert_eq "unsafe sprintf at 18:16" "$(grep -F "w10a.cpp:18:16: " <<<"$out_w10" | grep -F "[bugprone-unsafe-format-string]" | head -1 | wc -l)" 1
assert_eq "sprintf %99s is still unsafe" "$(grep -F "w10a.cpp:20:16: " <<<"$out_w10" | grep -F "[bugprone-unsafe-format-string]" | head -1 | wc -l)" 1
assert_eq "unsafe scanf at 21:9" "$(grep -F "w10a.cpp:21:9: " <<<"$out_w10" | grep -F "[bugprone-unsafe-format-string]" | head -1 | wc -l)" 1
assert_not_contains "bounded formats are fine" "$out_w10" "w10a.cpp:19:"
assert_not_contains "width-bounded scanf is fine" "$out_w10" "w10a.cpp:22:"
assert_eq "zero initializer at 25:16" "$(grep -F "w10a.cpp:25:16: " <<<"$out_w10" | grep -F "[readability-redundant-zero-initializer]" | head -1 | wc -l)" 1
assert_eq "zero initializer at 26:14" "$(grep -F "w10a.cpp:26:14: " <<<"$out_w10" | grep -F "[readability-redundant-zero-initializer]" | head -1 | wc -l)" 1
assert_not_contains "multi-element initializer is fine" "$out_w10" "w10a.cpp:27:"
assert_not_contains "deduced bound is fine" "$out_w10" "w10a.cpp:28:"
assert_eq "pragma comment at 29:1" "$(grep -F "w10a.cpp:29:1: " <<<"$out_w10" | grep -F "[portability-avoid-pragma-comment]" | head -1 | wc -l)" 1
assert_not_contains "pragma once is not pragma comment" "$out_w10" "w10a.cpp:30:"
assert_eq "virtual destructor at 32:3" "$(grep -F "w10a.cpp:32:3: " <<<"$out_w10" | grep -F "[portability-template-virtual-member-function]" | head -1 | wc -l)" 1
assert_eq "virtual member at 33:3" "$(grep -F "w10a.cpp:33:3: " <<<"$out_w10" | grep -F "[portability-template-virtual-member-function]" | head -1 | wc -l)" 1
assert_not_contains "non-template and non-virtual members are fine" "$out_w10" "w10a.cpp:36:"
assert_eq "to_underlying at 38:23" "$(grep -F "w10a.cpp:38:23: " <<<"$out_w10" | grep -F "[modernize-use-to-underlying]" | head -1 | wc -l)" 1
assert_not_contains "cast of a plain variable is not flagged" "$out_w10" "w10a.cpp:39:"
for chk in bugprone-macro-condition bugprone-unsafe-format-string readability-redundant-zero-initializer portability-template-virtual-member-function portability-avoid-pragma-comment modernize-use-to-underlying; do
  assert_contains "wave10 list-checks $chk" "$("$BIN" --list-checks --checks="-*,${chk}")" "$chk"
done

for ext in "$(dirname "${BASH_SOURCE[0]}")"/ext/*.sh; do
  . "$ext"
done

echo ""
echo "edg-tidy tests: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
