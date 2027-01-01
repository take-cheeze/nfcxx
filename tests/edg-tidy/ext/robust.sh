# Front-end robustness and header reporting. Expected lines are clang-tidy 23's.
echo "=== robust: front-end crashes, semantic findings in headers ==="

D="$TMP/robust"
mkdir -p "$D/inc" "$D/sys"
# readability-braces-around-statements is a token check, the other a semantic one.
C='-*,readability-braces-around-statements,misc-use-internal-linkage'
BRACES="statement should be inside braces [readability-braces-around-statements]"

# A large static set of strings in C++20 used to crash EDG's constexpr
# interpreter (fixed by scripts/setup-edg-tidy.sh).
{
  echo '#include <string>'
  echo '#include <unordered_set>'
  printf 'bool f(const std::string &s) {\n  static const std::unordered_set<std::string> k = {'
  for i in $(seq 120); do printf '"k%s",' "$i"; done
  printf '};\n  return k.count(s) > 0;\n}\nint g(int a) { if (a) return 1; return 0; }\n'
} > "$D/big.cc"
rc=0
out=$("$BIN" --semantic --checks="$C" "$D/big.cc" -- -std=c++20 2>&1) || rc=$?
assert_eq "robust: large static set, exit status" "$rc" 0
assert_contains "robust: large static set, semantic finding" "$out" "big.cc:3:6: warning: function 'f' can be made static"
assert_contains "robust: large static set, token finding" "$out" "big.cc:7:22: warning: $BRACES"

# A front end that dies keeps the token findings, says so and fails.
printf 'int f(int a) { if (a) return 1; return 0; }\n' > "$D/c.cc"
printf 'int g(int a) { if (a) return 1; return 0; }\n' > "$D/e.cc"
cp "$D/c.cc" "$D/c.orig"
rc=0
out=$(EDG_TIDY_TEST_CRASH=1 "$BIN" --semantic --checks="$C" "$D/c.cc" -- -std=c++20 2>&1) || rc=$?
assert_eq "robust: crash, exit status" "$rc" 1
assert_contains "robust: crash, token finding kept" "$out" "c.cc:1:22: warning: $BRACES"
assert_contains "robust: crash, reported" "$out" "edg-tidy: error: the EDG front end crashed (signal 11"
rc=0
out=$(EDG_TIDY_TEST_CRASH=1 "$BIN" -j2 --semantic --checks="$C" "$D/c.cc" "$D/e.cc" -- -std=c++20 2>&1) || rc=$?
assert_eq "robust: crash with -j2, exit status" "$rc" 1
assert_contains "robust: crash with -j2, first file" "$out" "c.cc:1:22: warning: $BRACES"
assert_contains "robust: crash with -j2, second file" "$out" "e.cc:1:22: warning: $BRACES"
out=$(EDG_TIDY_TEST_CRASH=1 "$BIN" --fix --semantic --checks="$C" "$D/c.cc" -- -std=c++20 2>&1) || true
assert_contains "robust: crash, no fixes" "$out" "Fixes have NOT been applied"
assert_eq "robust: crash, file unchanged" "$(cat "$D/c.cc")" "$(cat "$D/c.orig")"

# A front end that hangs is stopped, with the same result.
rc=0
out=$(EDG_TIDY_TEST_HANG=1 EDG_TIDY_SEMANTIC_TIMEOUT=1 "$BIN" --semantic --checks="$C" "$D/c.cc" -- -std=c++20 2>&1) || rc=$?
assert_eq "robust: hang, exit status" "$rc" 1
assert_contains "robust: hang, token finding kept" "$out" "c.cc:1:22: warning: $BRACES"
assert_contains "robust: hang, reported" "$out" "edg-tidy: error: the EDG front end did not finish in 1 s of CPU time"

# A generic lambda under a block-scope using-directive made the front end loop.
rc=0
out=$(EDG_TIDY_SEMANTIC_TIMEOUT=60 "$BIN" --semantic --checks='*' "$ROOT/tests/cases/using_directive_nested_namespace.cpp" -- -std=c++17 2>&1) || rc=$?
assert_eq "robust: using-directive and generic lambda, exit status" "$rc" 0
assert_not_contains "robust: using-directive and generic lambda, compiles" "$out" "Found compiler error"

# Semantic findings in headers follow the header filter and system headers.
cat > "$D/inc/own.h" <<'EOF'
#pragma once
struct Base {
  virtual ~Base() = default;
  virtual void run(int a);
};
struct Derived : Base {
  void run(int a);
};
inline int twice(int x, int unused) { return x * 2; }
inline int quiet(int unused) { return 1; }  // NOLINT
EOF
cat > "$D/inc/more.h" <<'EOF'
#pragma once
inline int thrice(int x, int extra) { return x * 3; }
EOF
cat > "$D/sys/lib.h" <<'EOF'
#pragma once
inline int lib_fn(int unused) { return 1; }
EOF
cat > "$D/m.cc" <<'EOF'
#include "own.h"
#include "more.h"
#include <lib.h>
int main() { Derived d; d.run(twice(1, 2) + thrice(1, 2) + quiet(1) + lib_fn(1)); }
EOF
robust_run() {
  "$BIN" --semantic --checks='-*,modernize-use-override,misc-unused-parameters,misc-use-internal-linkage' \
    "$@" "$D/m.cc" -- -std=c++20 -I"$D/inc" -isystem "$D/sys" 2>&1 || true
}
OVERRIDE="inc/own.h:7:8: warning: annotate this function with 'override'"
TWICE="inc/own.h:9:29: warning: parameter 'unused' is unused [misc-unused-parameters]"
THRICE="inc/more.h:2:30: warning: parameter 'extra' is unused [misc-unused-parameters]"
LIB="sys/lib.h:2:23: warning: parameter 'unused' is unused [misc-unused-parameters]"
out=$(robust_run)
assert_contains "robust: header override" "$out" "$OVERRIDE"
assert_contains "robust: header unused parameter" "$out" "$TWICE"
assert_contains "robust: second header" "$out" "$THRICE"
# No system header, and no main-file-only check, in a header.
assert_eq "robust: each header finding once, nothing else" "$(grep -c 'warning:' <<<"$out")" 3
assert_contains "robust: NOLINT in a header" "$out" "Suppressed 1 warnings (1 NOLINT)"
out=$(robust_run --header-filter=)
assert_not_contains "robust: empty header filter" "$out" "warning:"
out=$(robust_run --header-filter=more)
assert_contains "robust: header filter matches" "$out" "$THRICE"
assert_not_contains "robust: header filter excludes the rest" "$out" "own.h"
out=$(robust_run --exclude-header-filter=own)
assert_contains "robust: exclude filter keeps others" "$out" "$THRICE"
assert_not_contains "robust: exclude filter" "$out" "own.h"
out=$(robust_run --system-headers)
assert_contains "robust: system headers" "$out" "$LIB"
assert_eq "robust: system headers, count" "$(grep -c 'warning:' <<<"$out")" 4

# A fix in a header goes to that header.
cp "$D/m.cc" "$D/m.orig"
robust_run --fix >/dev/null
assert_contains "robust: fix applied in the header" "$(cat "$D/inc/own.h")" "void run(int a) override;"
assert_eq "robust: main file untouched" "$(cat "$D/m.cc")" "$(cat "$D/m.orig")"

# A std::tie of more values than EDG's default instantiation depth of 64: the
# file has no compile error, as with clang's depth of 1024.
{
  printf '#include <tuple>\nvoid f(int &p) {\n'
  for i in $(seq 0 79); do printf '  int v%s = 0;\n' "$i"; done
  printf '  auto t = std::tie(v0'
  for i in $(seq 1 79); do printf ', v%s' "$i"; done
  printf ');\n  std::get<0>(t) = p;\n}\n'
} >"$TMP/deep.cpp"
out=$("$BIN" --semantic --checks='-*,misc-const-correctness' "$TMP/deep.cpp" -- -std=c++17 2>&1 || true)
assert_not_contains "robust: deep template instantiation" "$out" "compiler error"
assert_contains "robust: deep template file is checked" "$out" "misc-const-correctness"
