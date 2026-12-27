#!/usr/bin/env bash
# Regression and idempotence tests for tools/edg-format (Option 1: EDG lexer + clang-format pipeline).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
FMT="${EDG_FORMAT_BIN:-$ROOT/build/edg-format/edg-format}"

if [ ! -x "$FMT" ]; then
  echo "edg-format not built; run scripts/setup-edg-format.sh && make -C tools/edg-format" >&2
  exit 1
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

PASS=0
FAIL=0

assert_eq() {
  local name="$1" expected="$2" actual="$3"
  if [ "$expected" = "$actual" ]; then
    echo "PASS: $name"
    PASS=$((PASS + 1))
  else
    echo "FAIL: $name" >&2
    diff -u <(printf '%s\n' "$expected") <(printf '%s\n' "$actual") >&2 || true
    FAIL=$((FAIL + 1))
  fi
}

# 1. C++26 reflection, templates, #include sorting, #define, #if 0 dead branch
out="$(printf '%s\n' \
  '#include <vector>' \
  '#include <algorithm>' \
  '#include "foo.h"' \
  '' \
  '#define ADD(a,b) ((a)+(b))' \
  '#if 0' \
  'int dead_branch( int * x ){return *x+1;}' \
  '#else' \
  'namespace nfcxx{' \
  'template<typename T> auto add(const T& a,const T& b)->T{return a+b;}' \
  '// C++26 reflection' \
  'constexpr auto r=^^int;' \
  '[:r:] val=42;' \
  '}' \
  '#endif' \
  | "$FMT" --style=LLVM)"

exp="$(printf '%s\n' \
  '#include "foo.h"' \
  '#include <algorithm>' \
  '#include <vector>' \
  '' \
  '#define ADD(a,b) ((a)+(b))' \
  '#if 0' \
  'int dead_branch(int *x) {' \
  '  return *x + 1;' \
  '}' \
  '#else' \
  'namespace nfcxx {' \
  'template <typename T>' \
  'auto add(const T &a, const T &b) -> T {' \
  '  return a + b;' \
  '}' \
  '// C++26 reflection' \
  'constexpr auto r = ^^int;' \
  '[:r:] val = 42;' \
  '}' \
  '#endif')"
assert_eq "cpp26_reflection_and_pp" "$exp" "$out"

# 2. PointerAlignment: Left vs Right
out_left="$(printf 'int * x = &y; const char*s = "hi";\n' | "$FMT" --style='{BasedOnStyle: LLVM, PointerAlignment: Left}')"
assert_eq "pointer_alignment_left" $'int* x = &y;\nconst char* s = "hi";' "$out_left"

out_right="$(printf 'int* x = &y; const char * s = "hi";\n' | "$FMT" --style='{BasedOnStyle: LLVM, PointerAlignment: Right}')"
assert_eq "pointer_alignment_right" $'int *x = &y;\nconst char *s = "hi";' "$out_right"

# 3. BreakBeforeBraces: Allman vs Attach
out_allman="$(printf 'int f(int x){if(x>0){return x;}return 0;}\n' | "$FMT" --style='{BasedOnStyle: LLVM, BreakBeforeBraces: Allman}')"
exp_allman="$(printf '%s\n' \
  'int f(int x)' \
  '{' \
  '  if (x > 0)' \
  '  {' \
  '    return x;' \
  '  }' \
  '  return 0;' \
  '}')"
assert_eq "braces_allman" "$exp_allman" "$out_allman"

# 4. CUDA kernel launch <<<...>>>
out_cuda="$(printf '__global__ void k(float*a){a[0]=1.0f;} void run(float*d){k<<<grid,block>>>(d);}\n' \
  | "$FMT" -x cuda --style=nfcxx)"
exp_cuda="$(printf '%s\n' \
  '__global__ void k(float *a)' \
  '{' \
  '  a[0] = 1.0f;' \
  '}' \
  'void run(float *d)' \
  '{' \
  '  k<<<grid, block>>>(d);' \
  '}')"
assert_eq "cuda_kernel_launch" "$exp_cuda" "$out_cuda"

# 5. clang-format off / on verbatim passthrough
out_off="$(printf '%s\n' \
  'int a=1;' \
  '// clang-format off' \
  'int   matrix[2][2] = { 1,  2,' \
  '                       3,  4 };' \
  '// clang-format on' \
  'int b=2;' \
  | "$FMT" --style=LLVM)"
exp_off="$(printf '%s\n' \
  'int a = 1;' \
  '// clang-format off' \
  'int   matrix[2][2] = { 1,  2,' \
  '                       3,  4 };' \
  '// clang-format on' \
  'int b = 2;')"
assert_eq "clang_format_off_on" "$exp_off" "$out_off"

# 6. Line wrapping past ColumnLimit
out_wrap="$(printf 'int result = compute_something(first_argument, second_argument, third_argument, fourth_argument);\n' \
  | "$FMT" --style='{BasedOnStyle: LLVM, ColumnLimit: 50}')"
max_len="$(printf '%s\n' "$out_wrap" | awk '{if (length > m) m = length} END {print m}')"
if [ "$max_len" -le 50 ]; then
  echo "PASS: column_limit_wrapping (max_len=$max_len <= 50)"
  PASS=$((PASS + 1))
else
  echo "FAIL: column_limit_wrapping (max_len=$max_len > 50)" >&2
  printf '%s\n' "$out_wrap" >&2
  FAIL=$((FAIL + 1))
fi

# 7. nfcxx and rmc presets + --dump-config
nfcxx_cfg="$("$FMT" --style=nfcxx --dump-config)"
rmc_cfg="$("$FMT" --style=rmc --dump-config)"
if printf '%s' "$nfcxx_cfg" | grep -q 'BasedOnStyle: nfcxx' && \
   printf '%s' "$rmc_cfg" | grep -q 'BasedOnStyle: rmc'; then
  echo "PASS: nfcxx_and_rmc_presets"
  PASS=$((PASS + 1))
else
  echo "FAIL: nfcxx_and_rmc_presets" >&2
  FAIL=$((FAIL + 1))
fi

# 8. --dry-run --Werror and -i in-place mode
printf 'int x=1;\n' > "$TMP/in.c"
if "$FMT" --dry-run --Werror --style=rmc "$TMP/in.c" 2>/dev/null; then
  echo "FAIL: dry_run_werror_detects_unformatted" >&2
  FAIL=$((FAIL + 1))
else
  echo "PASS: dry_run_werror_detects_unformatted"
  PASS=$((PASS + 1))
fi
"$FMT" -i --style=rmc "$TMP/in.c"
if "$FMT" --dry-run --Werror --style=rmc "$TMP/in.c"; then
  echo "PASS: inplace_and_dry_run_clean"
  PASS=$((PASS + 1))
else
  echo "FAIL: inplace_and_dry_run_clean" >&2
  FAIL=$((FAIL + 1))
fi

# 8b. StatementMacros (EDG namespace macros + custom StatementMacros)
out_sm="$(printf '%s\n' \
  'BEGIN_EDG_NAMESPACE' \
  'int EDG_MAIN(int argc,char **argv);' \
  'END_EDG_NAMESPACE' \
  'USING_NAMESPACE_EDG' \
  'MY_CUSTOM_TAG' \
  'int x=1;' \
  | "$FMT" --style='{BasedOnStyle: nfcxx, StatementMacros: [MY_CUSTOM_TAG]}')"
exp_sm="$(printf '%s\n' \
  'BEGIN_EDG_NAMESPACE' \
  'int EDG_MAIN(int argc, char **argv);' \
  'END_EDG_NAMESPACE' \
  'USING_NAMESPACE_EDG' \
  'MY_CUSTOM_TAG' \
  'int x = 1;')"
assert_eq "statement_macros" "$exp_sm" "$out_sm"

# 8c. Trailing comment alignment
out_tc="$(printf '%s\n' \
  'int a=1; /* short */' \
  'int longer_name=2; /* aligned */' \
  | "$FMT" --style=nfcxx)"
exp_tc="$(printf '%s\n' \
  'int a = 1;            /* short */' \
  'int longer_name = 2;  /* aligned */')"
assert_eq "trailing_comment_alignment" "$exp_tc" "$out_tc"

# 8d. Multi-line initializer table preservation
out_tbl="$(printf '%s\n' \
  'static const int tbl[][2] = {' \
  '{1,2},' \
  '{3,4},' \
  '};' \
  | "$FMT" --style=nfcxx)"
exp_tbl="$(printf '%s\n' \
  'static const int tbl[][2] = {' \
  '  { 1, 2 },' \
  '  { 3, 4 },' \
  '};')"
assert_eq "multiline_initializer_table" "$exp_tbl" "$out_tbl"

# 8e. --lines=<start>:<end> range formatting (untouched lines stay verbatim)
out_rng="$(printf '%s\n' \
  'int   untouched_top=1;' \
  'int formatted_mid=2+3;' \
  'int   untouched_bot=4;' \
  | "$FMT" --style=LLVM --lines=2:2)"
exp_rng="$(printf '%s\n' \
  'int   untouched_top=1;' \
  'int formatted_mid = 2 + 3;' \
  'int   untouched_bot=4;')"
assert_eq "lines_range_formatting" "$exp_rng" "$out_rng"

# 8f. typedef struct/union/enum { ... } name_t; keeps } name_t; on one line
out_td="$(printf '%s\n' \
  'typedef struct { int x; int y; } point_t;' \
  'typedef enum {' \
  '  ST_OK = 0,' \
  '  ST_ERR = 1,' \
  '} status_t;' \
  | "$FMT" --style=rmc)"
exp_td="$(printf '%s\n' \
  'typedef struct {' \
  '  int x;' \
  '  int y;' \
  '} point_t;' \
  'typedef enum {' \
  '  ST_OK = 0,' \
  '  ST_ERR = 1,' \
  '} status_t;')"
assert_eq "typedef_struct_enum_closing_name" "$exp_td" "$out_td"

# 8g. Cpp11BracedListStyle: true vs false
out_bl_true="$(printf 'int a[2] = { 1, 2 };\n' | "$FMT" --style='{BasedOnStyle: LLVM, Cpp11BracedListStyle: true}')"
assert_eq "cpp11_braced_list_true" 'int a[2] = {1, 2};' "$out_bl_true"

out_bl_false="$(printf 'int a[2] = {1, 2};\n' | "$FMT" --style='{BasedOnStyle: LLVM, Cpp11BracedListStyle: false}')"
assert_eq "cpp11_braced_list_false" 'int a[2] = { 1, 2 };' "$out_bl_false"

# 8h. IncludeCategories regex priority sorting
cat > "$TMP/inc_style.clang-format" << 'EOF'
---
BasedOnStyle: LLVM
SortIncludes: CaseSensitive
IncludeCategories:
  - Regex:           '^<ext/.*\.h>'
    Priority:        2
    SortPriority:    0
    CaseSensitive:   false
  - Regex:           '^<.*\.h>'
    Priority:        1
    SortPriority:    0
    CaseSensitive:   false
  - Regex:           '^<.*'
    Priority:        2
    SortPriority:    0
    CaseSensitive:   false
  - Regex:           '.*'
    Priority:        3
    SortPriority:    0
    CaseSensitive:   false
...
EOF
out_ic="$(printf '%s\n' \
  '#include "local.h"' \
  '#include <vector>' \
  '#include <stdint.h>' \
  '#include <ext/hash_map.h>' \
  | "$FMT" --style="file:$TMP/inc_style.clang-format")"
exp_ic="$(printf '%s\n' \
  '#include <stdint.h>' \
  '#include <ext/hash_map.h>' \
  '#include <vector>' \
  '#include "local.h"')"
assert_eq "include_categories_regex_priority" "$exp_ic" "$out_ic"

# 8i. FixNamespaceComments (named and anonymous namespaces)
out_ns="$(printf '%s\n' \
  'namespace alpha {' \
  'int x = 1;' \
  '}' \
  'namespace {' \
  'int y = 2;' \
  '}' \
  | "$FMT" --style=rmc)"
exp_ns="$(printf '%s\n' \
  'namespace alpha {' \
  'int x = 1;' \
  '}  // namespace alpha' \
  'namespace {' \
  'int y = 2;' \
  '}  // namespace')"
assert_eq "fix_namespace_comments" "$exp_ns" "$out_ns"

# 8j. BinPackParameters: false & BreakBeforeTernaryOperators: true
out_bpp="$(printf 'static void set_entry(int entry, unsigned klass, unsigned f0, unsigned f1, unsigned f2, unsigned f3);\n' \
  | "$FMT" --style='{BasedOnStyle: rmc, BinPackParameters: false, ColumnLimit: 80}')"
exp_bpp="$(printf '%s\n' \
  'static void set_entry(int entry,' \
  '                      unsigned klass,' \
  '                      unsigned f0,' \
  '                      unsigned f1,' \
  '                      unsigned f2,' \
  '                      unsigned f3);')"
assert_eq "bin_pack_parameters_false" "$exp_bpp" "$out_bpp"

out_tern="$(printf 'int very_long_result_name = some_long_condition_expr ? first_branch_value_here : second_branch_value_here;\n' \
  | "$FMT" --style='{BasedOnStyle: rmc, BreakBeforeTernaryOperators: true, ColumnLimit: 45}')"
if printf '%s\n' "$out_tern" | grep -q '^[[:space:]]*?' && \
   printf '%s\n' "$out_tern" | grep -q '^[[:space:]]*:'; then
  echo "PASS: break_before_ternary_operators"
  PASS=$((PASS + 1))
else
  echo "FAIL: break_before_ternary_operators" >&2
  printf '%s\n' "$out_tern" >&2
  FAIL=$((FAIL + 1))
fi

# 8k. --style=rmc preset matches rpg-maker-clone Chromium-based config
if printf '%s' "$rmc_cfg" | grep -q 'IndentWidth: 2' && \
   printf '%s' "$rmc_cfg" | grep -q 'ContinuationIndentWidth: 4' && \
   printf '%s' "$rmc_cfg" | grep -q 'ColumnLimit: 80' && \
   printf '%s' "$rmc_cfg" | grep -q 'AccessModifierOffset: -1' && \
   printf '%s' "$rmc_cfg" | grep -q 'PointerAlignment: Left' && \
   printf '%s' "$rmc_cfg" | grep -q 'BreakBeforeBraces: Attach' && \
   printf '%s' "$rmc_cfg" | grep -q 'Cpp11BracedListStyle: true' && \
   printf '%s' "$rmc_cfg" | grep -q 'FixNamespaceComments: true' && \
   printf '%s' "$rmc_cfg" | grep -q 'BinPackParameters: false' && \
   printf '%s' "$rmc_cfg" | grep -q 'BreakBeforeTernaryOperators: true' && \
   printf '%s' "$rmc_cfg" | grep -q 'SortIncludes: CaseSensitive'; then
  echo "PASS: rmc_preset_chromium_alignment"
  PASS=$((PASS + 1))
else
  echo "FAIL: rmc_preset_chromium_alignment" >&2
  printf '%s\n' "$rmc_cfg" >&2
  FAIL=$((FAIL + 1))
fi

# 9. Idempotence on real nfcxx & mrbbc (rmc) source files
for f in \
  "$ROOT/be/nfcxx_edg_entry.c" \
  "$ROOT/lib/proof_cpp_contract.h" \
  "$ROOT/tests/mrbbc/runtime/mrbrt.c" \
  "$ROOT/tools/edg-format/style.cc"; do
  [ -f "$f" ] || continue
  base="$(basename "$f")"
  "$FMT" --style=nfcxx "$f" > "$TMP/$base.1"
  "$FMT" --style=nfcxx "$TMP/$base.1" > "$TMP/$base.2"
  if diff -u "$TMP/$base.1" "$TMP/$base.2" > "$TMP/$base.diff"; then
    echo "PASS: idempotent ($base)"
    PASS=$((PASS + 1))
  else
    echo "FAIL: idempotent ($base)" >&2
    head -n 30 "$TMP/$base.diff" >&2
    FAIL=$((FAIL + 1))
  fi
done

echo ""
echo "edg-format tests: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
