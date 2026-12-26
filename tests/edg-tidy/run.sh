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
assert_not_contains "macro-parentheses GOOD_ADD clean" "$out" "tier1.cc:4:"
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
  explicit Widget(double d) : val((int)d) {}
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

echo ""
echo "edg-tidy tests: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
