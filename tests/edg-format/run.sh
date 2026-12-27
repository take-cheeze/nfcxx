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
  'int dead_branch(int *x) { return *x + 1; }' \
  '#else' \
  'namespace nfcxx {' \
  'template <typename T> auto add(const T &a, const T &b) -> T { return a + b; }' \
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

# Style options: expected text is clang-format 18 output
assert_eq "unbraced_bodies_split" "$(cat <<'EOF'
void f(int n) {
  if (n)
    a();
  if (n)
    b();
  else
    c();
  for (;;)
    d();
  while (n)
    e();
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM}'
void f(int n) {
  if (n) a();
  if (n)
    b();
  else
    c();
  for (;;) d();
  while (n) e();
}
EOF
)"
assert_eq "short_if_without_else" "$(cat <<'EOF'
void f(int n) {
  if (n) a();
  if (n)
    b();
  else
    c();
  for (;;)
    d();
  while (n)
    e();
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, AllowShortIfStatementsOnASingleLine: WithoutElse}'
void f(int n) {
  if (n) a();
  if (n)
    b();
  else
    c();
  for (;;) d();
  while (n) e();
}
EOF
)"
assert_eq "short_if_all" "$(cat <<'EOF'
void f(int n) {
  if (n) a();
  if (n) b();
  else c();
  for (;;)
    d();
  while (n)
    e();
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, AllowShortIfStatementsOnASingleLine: AllIfsAndElse}'
void f(int n) {
  if (n) a();
  if (n)
    b();
  else
    c();
  for (;;) d();
  while (n) e();
}
EOF
)"
assert_eq "short_loops" "$(cat <<'EOF'
void f(int n) {
  if (n)
    a();
  if (n)
    b();
  else
    c();
  for (;;) d();
  while (n) e();
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, AllowShortLoopsOnASingleLine: true}'
void f(int n) {
  if (n) a();
  if (n)
    b();
  else
    c();
  for (;;) d();
  while (n) e();
}
EOF
)"
assert_eq "dangling_else" "$(cat <<'EOF'
void f() {
  if (a)
    if (b)
      x();
    else
      y();
  else
    z();
  do
    n--;
  while (n);
  if (c) {
    d();
  }
  e();
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM}'
void f() {
if (a) if (b) x(); else y(); else z();
do n--; while (n);
if (c) { d(); }
e();
}
EOF
)"
assert_eq "short_functions_all" "$(cat <<'EOF'
int g() { return 1; }
struct S {
  int f() { return 2; }
};
int h() {
  a();
  return 1;
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM}'
int g()
{
  return 1;
}
struct S {
  int f() {
    return 2;
  }
};
int h() {
  a();
  return 1;
}
EOF
)"
assert_eq "short_functions_inline" "$(cat <<'EOF'
int g() {
  return 1;
}
struct S {
  int f() { return 2; }
};
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, AllowShortFunctionsOnASingleLine: Inline}'
int g() { return 1; }
struct S {
  int f() { return 2; }
};
EOF
)"
assert_eq "short_functions_none" "$(cat <<'EOF'
int g() {
  return 1;
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, AllowShortFunctionsOnASingleLine: None}'
int g() { return 1; }
EOF
)"
assert_eq "short_enums_off" "$(cat <<'EOF'
enum E {
  A,
  B
};
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, AllowShortEnumsOnASingleLine: false}'
enum E { A, B };
EOF
)"
assert_eq "short_enums_on" "$(cat <<'EOF'
enum E { A, B };
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM}'
enum E {
  A,
  B
};
EOF
)"
assert_eq "short_case_labels" "$(cat <<'EOF'
void f(int n) {
  switch (n) {
  case 1: a(); break;
  default: break;
  }
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, AllowShortCaseLabelsOnASingleLine: true}'
void f(int n) {
  switch (n) {
  case 1:
    a();
    break;
  default:
    break;
  }
}
EOF
)"
assert_eq "short_blocks_always" "$(cat <<'EOF'
void f(int n) {
  if (n) { a(); }
  while (n) { --n; }
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, AllowShortBlocksOnASingleLine: Always, AllowShortIfStatementsOnASingleLine: AllIfsAndElse, AllowShortLoopsOnASingleLine: true}'
void f(int n) {
  if (n) {
    a();
  }
  while (n) {
    --n;
  }
}
EOF
)"
assert_eq "keep_empty_lines_at_block_start_off" "$(cat <<'EOF'
void f() {
  a();

  b();
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, KeepEmptyLinesAtTheStartOfBlocks: false}'
void f() {

  a();

  b();
}
EOF
)"
assert_eq "empty_line_before_access_logical_block" "$(cat <<'EOF'
class C {
  int m;

public:
  int n;
};
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM}'
class C {
  int m;
public:
  int n;
};
EOF
)"
assert_eq "empty_line_before_access_never" "$(cat <<'EOF'
class C {
  int m;
public:
  int n;
};
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, EmptyLineBeforeAccessModifier: Never}'
class C {
  int m;

public:
  int n;
};
EOF
)"
assert_eq "align_consecutive" "$(cat <<'EOF'
#define A           1
#define LONGER_NAME 22
#define F(x)        ((x) + 1)
void f() {
  int a         = 1;
  double bbbbbb = 2.0;
  a += 3;
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, AlignConsecutiveAssignments: Consecutive, AlignConsecutiveMacros: Consecutive}'
#define A 1
#define LONGER_NAME 22
#define F(x) ((x) + 1)
void f() {
  int a = 1;
  double bbbbbb = 2.0;
  a += 3;
}
EOF
)"
assert_eq "escaped_newlines_right" "$(cat <<'EOF'
#define M(a)                                                                   \
  a();                                                                         \
  b();
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM}'
#define M(a) \
  a(); \
  b();
EOF
)"
assert_eq "escaped_newlines_left" "$(cat <<'EOF'
#define M(a) \
  a();       \
  long_name_here();
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, AlignEscapedNewlines: Left}'
#define M(a) \
  a(); \
  long_name_here();
EOF
)"
assert_eq "spacing_options" "$(cat <<'EOF'
template<class T> struct S {
  unsigned b:1;
  S(): m(! a) {}
};
void f() {
  for (auto x: v)
    w[ x ]= 1;
  g(Foo {1});
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, SpaceAfterLogicalNot: true, SpaceAfterTemplateKeyword: false, SpaceBeforeAssignmentOperators: false, SpaceBeforeCpp11BracedList: true, SpaceBeforeCtorInitializerColon: false, SpaceBeforeRangeBasedForLoopColon: false, SpacesInSquareBrackets: true, BitFieldColonSpacing: None}'
template <class T>
struct S {
  unsigned b : 1;
  S() : m(!a) {}
};
void f() {
  for (auto x : v) w[x] = 1;
  g(Foo{1});
}
EOF
)"
assert_eq "spacing_case_and_inheritance" "$(cat <<'EOF'
class D: public B {};
void f(int n) {
  switch (n) {
  case 1 :
    break;
  }
}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, SpaceBeforeCaseColon: true, SpaceBeforeInheritanceColon: false}'
class D : public B {};
void f(int n) {
  switch (n) {
  case 1:
    break;
  }
}
EOF
)"
assert_eq "template_declarations_multiline" "$(cat <<'EOF'
template <class T> void f(T x) {}
template <class T> struct S {
  int a;
};
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM}'
template <class T>
void f(T x) {}
template <class T>
struct S {
  int a;
};
EOF
)"
assert_eq "template_declarations_yes" "$(cat <<'EOF'
template <class T>
void f(T x) {}
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM, AlwaysBreakTemplateDeclarations: Yes}'
template <class T> void f(T x) {}
EOF
)"
assert_eq "direct_init_braces" "$(cat <<'EOF'
struct S {
  Foo y{1};
};
EOF
)" "$(cat <<'EOF' | "$FMT" --style='{BasedOnStyle: LLVM}'
struct S {
  Foo y{1};
};
EOF
)"
assert_eq "insert_newline_at_eof" 'a;\n' "$(printf 'a;' | "$FMT" --style='{InsertNewlineAtEOF: true}' | od -An -c | tr -d ' ')"
assert_eq "no_newline_at_eof_by_default" "a;" "$(printf 'a;' | "$FMT" --style=LLVM | od -An -c | tr -d ' ')"
assert_eq "line_ending_derive_crlf" 'a;\r\nb;\r\n' "$(printf 'a;\r\nb;\r\n' | "$FMT" --style=LLVM | od -An -c | tr -d ' ')"
assert_eq "line_ending_lf" 'a;\nb;\n' "$(printf 'a;\r\nb;\r\n' | "$FMT" --style='{LineEnding: LF}' | od -An -c | tr -d ' ')"

# Source positions: EDG counts characters, not bytes, and skips a BOM.
printf 'int   a=1; /*\xc2\xab\xe2\x80\xa6*/\nconst char *s = "\xa4\xa2x\xe3\x81";int   b=2;\n' > "$TMP/u8.cpp"
printf 'int a = 1; /*\xc2\xab\xe2\x80\xa6*/\nconst char *s = "\xa4\xa2x\xe3\x81";\nint b = 2;\n' > "$TMP/u8.want"
"$FMT" --style=LLVM "$TMP/u8.cpp" > "$TMP/u8.out"
if diff -a "$TMP/u8.want" "$TMP/u8.out" >/dev/null; then echo "PASS: utf8_columns"; PASS=$((PASS + 1))
else echo "FAIL: utf8_columns" >&2; cat -v "$TMP/u8.out" >&2; FAIL=$((FAIL + 1)); fi

printf '\xef\xbb\xbfint   a=1; // \xc3\xa9\n' > "$TMP/bom.cpp"
printf '\xef\xbb\xbfint a = 1; // \xc3\xa9\n' > "$TMP/bom.want"
"$FMT" --style=LLVM "$TMP/bom.cpp" > "$TMP/bom.out"
if cmp -s "$TMP/bom.want" "$TMP/bom.out"; then echo "PASS: bom_columns"; PASS=$((PASS + 1))
else echo "FAIL: bom_columns" >&2; od -c "$TMP/bom.out" >&2; FAIL=$((FAIL + 1)); fi

printf 'auto a = ID(R"x(p\n"q\n)x"_sv);\nint   text;\n' > "$TMP/raw.cpp"
printf 'auto a = ID(R"x(p\n"q\n)x"_sv);\nint text;\n' > "$TMP/raw.want"
"$FMT" --style=LLVM "$TMP/raw.cpp" > "$TMP/raw.out"
if diff "$TMP/raw.want" "$TMP/raw.out" >/dev/null; then echo "PASS: suffixed_raw_string"; PASS=$((PASS + 1))
else echo "FAIL: suffixed_raw_string" >&2; cat "$TMP/raw.out" >&2; FAIL=$((FAIL + 1)); fi

# A `//` comment after a macro call without `;` must not swallow the next one.
printf 'void f() {\n  GUARD({\n    // first\n    // second\n    g();\n  });\n}\n' > "$TMP/cm.cpp"
"$FMT" --style=LLVM "$TMP/cm.cpp" > "$TMP/cm.out"
if ! grep -q '//.*//' "$TMP/cm.out" && grep -q '// second' "$TMP/cm.out"; then
  echo "PASS: comment_lines_stay_apart"; PASS=$((PASS + 1))
else echo "FAIL: comment_lines_stay_apart" >&2; cat "$TMP/cm.out" >&2; FAIL=$((FAIL + 1)); fi

printf 'void f() {\n  nfcxx_ci_code code = {NULL, integer_type(nfcxx_cint_int(fk)), NULL}, *c = &code;\n}\n' > "$TMP/decl.cpp"
"$FMT" --style=Google "$TMP/decl.cpp" > "$TMP/decl.1"
"$FMT" --style=Google "$TMP/decl.1" > "$TMP/decl.2"
if cmp -s "$TMP/decl.1" "$TMP/decl.2"; then echo "PASS: idempotent (braced init, two declarators)"; PASS=$((PASS + 1))
else echo "FAIL: idempotent (braced init, two declarators)" >&2; diff "$TMP/decl.1" "$TMP/decl.2" >&2; FAIL=$((FAIL + 1)); fi

echo ""
echo "edg-format tests: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
