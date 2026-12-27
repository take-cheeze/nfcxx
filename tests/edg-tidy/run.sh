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
  if printf '%s\n' "$haystack" | grep -Fq -- "$needle"; then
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
  if printf '%s\n' "$haystack" | grep -Fq -- "$needle"; then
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
assert_not_contains "explicit-ctor move ctor clean" "$out" "tier2.cc:34:"
assert_not_contains "explicit-ctor 3-arg ctor clean" "$out" "tier2.cc:35:"
# readability-const-return-type
assert_contains "const-return-type const int" "$out" "tier2.cc:39:"
assert_not_contains "const-return-type const int* clean" "$out" "tier2.cc:40:"
assert_contains "const-return-type int* const" "$out" "tier2.cc:41:"
assert_not_contains "const-return-type const int& clean" "$out" "tier2.cc:42:"
# misc-unused-parameters
assert_contains "unused-parameters unused_x" "$out" "parameter 'unused_x' is unused [misc-unused-parameters]"
assert_not_contains "unused-parameters used clean" "$out" "parameter 'used' is unused"
assert_not_contains "unused-parameters maybe_unused clean" "$out" "parameter 'ok_unused' is unused"
# performance-unnecessary-value-param
assert_contains "value-param NonTrivial" "$out" "the parameter 'nt' is copied"
assert_contains "value-param std::string" "$out" "the parameter 's' is copied"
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
assert_contains ".clang-tidy upgrades to error" "$out_cfg" "error: use nullptr [modernize-use-nullptr]"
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
  int c = (int)3.14;
  if (flag == true) {
    goto done;
  }
  if (c = 5) {
    arr[0] = c;
  }
  const char *s[] = { "a" "b", "c" };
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
  const std::string cs = "hi";
  std::string moved = std::move(cs);
  (void)moved;
  DerivedNear dn;
  take_base(dn);
}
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
assert_contains "bugprone-unused-return-value" "$out_t2x" "[bugprone-unused-return-value]"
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
  (void)np; (void)sc;
  auto u1 = std::unique_ptr<int>(new int(1));
  auto s1 = std::shared_ptr<int>(new int(2));
  (void)u1; (void)s1;

  vec.push_back(std::string("hi"));
  for (int i = 0; i < 10; ++i) {
    s = s + "x";
    vec.push_back(s);
  }
}
EOF
out_w2t1="$("$BIN" --fast "$TMP/wave2_t1.cpp")"
assert_contains "modernize-concat-nested-namespaces" "$out_w2t1" "[modernize-concat-nested-namespaces]"
assert_contains "readability-avoid-const-params-in-decls" "$out_w2t1" "[readability-avoid-const-params-in-decls]"
assert_contains "cppcoreguidelines-pro-type-vararg" "$out_w2t1" "[cppcoreguidelines-pro-type-vararg]"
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
assert_contains "performance-no-automatic-move" "$out_w2t2" "[performance-no-automatic-move]"
assert_contains "performance-for-range-copy" "$out_w2t2" "[performance-for-range-copy]"
assert_contains "bugprone-integer-division" "$out_w2t2" "[bugprone-integer-division]"
assert_contains "bugprone-implicit-widening-of-multiplication-result" "$out_w2t2" "[bugprone-implicit-widening-of-multiplication-result]"
assert_contains "bugprone-signed-char-misuse" "$out_w2t2" "[bugprone-signed-char-misuse]"
assert_contains "bugprone-bool-pointer-implicit-conversion" "$out_w2t2" "[bugprone-bool-pointer-implicit-conversion]"
assert_contains "bugprone-infinite-loop" "$out_w2t2" "[bugprone-infinite-loop]"

echo ""
echo "edg-tidy tests: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
