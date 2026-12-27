# Command line and configuration. Expected lines are clang-tidy 23's.
echo "=== driver: command line and configuration ==="

D="$TMP/driver"
mkdir -p "$D/sub" "$D/inh"

cat > "$D/a.h" <<'EOF'
#define NULL 0
inline int *hf() { return NULL; }
EOF
cat > "$D/sub/b.h" <<'EOF'
inline int *hg() { return NULL; }
EOF
cat > "$D/a.cc" <<'EOF'
#include "a.h"
#include "sub/b.h"
int *f() { return NULL; } // NOLINT(modernize-use-nullptr)
// NOLINTBEGIN(modernize-use-nullptr)
int *g() { return NULL; }
// NOLINTEND(modernize-use-nullptr)
int *h() { return NULL; } // NOLINT()
int *i() { return NULL; } // NOLINT(modernize-*)
int *j() { return NULL; } // NOLINT (foo)
int *k() { return NULL; }
int *l() { return NULL; } // NOLINT(*,-modernize-use-nullptr)
int *m() { return NULL; } // NOLINTfoo
EOF
C='--checks=-*,modernize-use-nullptr'

# File names of the headers that reported; the main file as "main:<line>".
drv_rc() {
  if "$@" >/dev/null 2>&1; then echo 0; else echo $?; fi
}

drv_where() {
  sed -n -e "s|^$D/a\.cc:\([0-9]*\):.*|main:\1|p" -e "s|^/.*/driver/\(.*\):\([0-9]*\):[0-9]*: .*|\1:\2|p" | tr '\n' ' '
}

assert_eq "headers reported by default, NOLINT forms" \
  "$("$BIN" "$C" "$D/a.cc" 2>/dev/null | drv_where)" "main:7 main:10 main:12 a.h:2 sub/b.h:1 "
assert_eq "--header-filter" \
  "$("$BIN" "$C" --header-filter=sub "$D/a.cc" 2>/dev/null | drv_where)" "main:7 main:10 main:12 sub/b.h:1 "
assert_eq "--exclude-header-filter" \
  "$("$BIN" "$C" -exclude-header-filter sub "$D/a.cc" 2>/dev/null | drv_where)" "main:7 main:10 main:12 a.h:2 "
assert_eq "empty --header-filter" \
  "$("$BIN" "$C" --header-filter= "$D/a.cc" 2>/dev/null | drv_where)" "main:7 main:10 main:12 "
assert_eq "--line-filter" \
  "$("$BIN" "$C" --line-filter='[{"name":"a.cc","lines":[[7,8]]}]' "$D/a.cc" 2>/dev/null | drv_where)" "main:7 "
assert_eq "--quiet prints no summary" "$("$BIN" "$C" --quiet "$D/a.cc" 2>&1 >/dev/null)" ""
assert_contains "summary of suppressions" "$("$BIN" "$C" "$D/a.cc" 2>&1 >/dev/null)" "NOLINT)."

cat > "$D/pp.cc" <<'EOF'
#if 0
#include "a.h"
#endif
int x;
EOF
assert_eq "header behind #if 0 is not read" "$("$BIN" "$C" "$D/pp.cc" 2>&1)" ""

# Unmatched NOLINTBEGIN/END are errors.
cat > "$D/n.cc" <<'EOF'
#define NULL 0
// NOLINTBEGIN(modernize-use-nullptr)
int *d() { return NULL; }
// NOLINTEND(modernize-*)
EOF
out="$("$BIN" "$C" "$D/n.cc" 2>/dev/null)" || true
assert_eq "unmatched NOLINT exit code" "$(drv_rc "$BIN" "$C" "$D/n.cc")" 1
assert_contains "unmatched NOLINTBEGIN" "$out" "n.cc:2:4: error: unmatched 'NOLINTBEGIN' comment without a subsequent 'NOLINTEND' comment [clang-tidy-nolint]"
assert_contains "unmatched NOLINTEND" "$out" "n.cc:4:4: error: unmatched 'NOLINTEND' comment without a previous 'NOLINTBEGIN' comment [clang-tidy-nolint]"
assert_contains "unmatched block suppresses nothing" "$out" "n.cc:3:19: warning: use nullptr"

# Exit codes.
assert_eq "warnings exit 0" "$(drv_rc "$BIN" "$C" "$D/a.cc")" 0
assert_eq "werror exit 1" "$(drv_rc "$BIN" "$C" --warnings-as-errors='*' "$D/a.cc")" 1
assert_eq "no checks exit 1" "$(drv_rc "$BIN" --checks='-*' "$D/a.cc")" 1
assert_eq "--allow-no-checks" "$(drv_rc "$BIN" --checks='-*' --allow-no-checks "$D/a.cc")" 0
assert_eq "unknown option exit 1" "$(drv_rc "$BIN" --nosuch "$D/a.cc")" 1
assert_eq "missing file exit 1" "$(drv_rc "$BIN" "$D/nothere.cc")" 1
assert_eq "unknown config key exit 1" "$(drv_rc "$BIN" --config='{Bogus: 1}' "$D/a.cc")" 1
assert_eq "config and config-file exit 1" "$(drv_rc "$BIN" --config='{}' --config-file="$D/a.cc" "$D/a.cc")" 1

# CheckOptions through --config, --config-file and .clang-tidy with InheritParentConfig.
cat > "$D/o.cc" <<'EOF'
#define MYNULL 0
void f(int x, int y) {
  if (x) y = 1;
  if (x)
    y = 2;
  for (;x;)
    y =
      3;
  int *p = MYNULL;
  int m = 3 + 5 + 8 + 16 + 42;
  double d = 2.0 + 0.0 + 1.0 + 100.0 + 3.5f;
}
EOF
drv_pos() { sed -n "s|^.*/o\.cc:\([0-9]*:[0-9]*\):.*|\1|p" | tr '\n' ' '; }
o=readability-braces-around-statements
assert_eq "ShortStatementLines" \
  "$("$BIN" --checks="-*,$o" --config="{CheckOptions: {$o.ShortStatementLines: 2}}" "$D/o.cc" 2>/dev/null | drv_pos)" "6:12 "
o=readability-magic-numbers
assert_eq "magic numbers: clang-tidy defaults" \
  "$("$BIN" --checks="-*,$o" "$D/o.cc" 2>/dev/null | drv_pos)" "10:15 10:19 10:23 10:28 11:14 11:40 "
assert_eq "IgnoredIntegerValues, IgnorePowersOf2IntegerValues" \
  "$("$BIN" --checks="-*,$o" --config="{CheckOptions: {$o.IgnoredIntegerValues: '3;42', $o.IgnorePowersOf2IntegerValues: true}}" "$D/o.cc" 2>/dev/null | drv_pos)" "10:15 11:14 11:40 "
cat > "$D/cfg.yml" <<'EOF'
Checks:
  - -*
  - modernize-use-nullptr
CheckOptions:
  - key: modernize-use-nullptr.NullMacros
    value: 'MYNULL'
EOF
assert_eq "--config-file, list forms" "$("$BIN" --config-file="$D/cfg.yml" "$D/o.cc" 2>/dev/null | drv_pos)" "9:12 "

cat > "$D/.clang-tidy" <<'EOF'
Checks: >
  -*,modernize-use-nullptr,
  readability-function-size
CheckOptions:
  readability-function-size.ParameterThreshold: '2'
WarningsAsErrors: 'modernize-*'
EOF
cat > "$D/inh/.clang-tidy" <<'EOF'
InheritParentConfig: true
Checks: 'bugprone-branch-clone'
CheckOptions:
  readability-function-size.ParameterThreshold: 7
EOF
echo 'void f(int a, int b, int c) {}' > "$D/fs.cc"
cp "$D/fs.cc" "$D/inh/fs.cc"
assert_contains "option from .clang-tidy" "$("$BIN" "$D/fs.cc" 2>/dev/null)" \
  "fs.cc:1:6: warning: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]"
assert_eq "child config overrides the option" "$("$BIN" "$D/inh/fs.cc" 2>/dev/null)" ""
assert_eq "--list-checks, inherited, sorted" "$("$BIN" --list-checks "$D/inh/fs.cc")" \
  "$(printf 'Enabled checks:\n    bugprone-branch-clone\n    modernize-use-nullptr\n    readability-function-size')"
assert_eq "--explain-config" "$("$BIN" --explain-config --checks=modernize-use-nullptr "$D/inh/fs.cc")" \
  "$(printf "'bugprone-branch-clone' is enabled in the %s/inh/.clang-tidy.\n'modernize-use-nullptr' is enabled in the command-line option '-checks'.\n'readability-function-size' is enabled in the %s/.clang-tidy." "$D" "$D")"
out="$("$BIN" --dump-config "$D/inh/fs.cc")"
assert_contains "--dump-config option" "$out" "  readability-function-size.ParameterThreshold: '7'"
assert_contains "--dump-config default" "$out" "  readability-function-size.StatementThreshold: '800'"
assert_contains "--dump-config werror" "$out" "WarningsAsErrors: 'modernize-*'"
assert_eq "--verify-config ok" "$(drv_rc "$BIN" --verify-config "$D/fs.cc")" 0
assert_eq "--verify-config unknown check" "$(drv_rc "$BIN" --verify-config --checks=no-such-check "$D/fs.cc")" 1
rm "$D/.clang-tidy"

# Compiler arguments.
printf 'struct B{virtual void f();};\n#ifdef D\nstruct C:B{void f();};\n#endif\n' > "$D/d.cc"
V='--checks=-*,modernize-use-override'
assert_contains "--extra-arg" "$("$BIN" "$V" --extra-arg=-DD "$D/d.cc" -- 2>&1)" "d.cc:3:17: warning:"
assert_contains "--extra-arg-before" "$("$BIN" "$V" --extra-arg-before -DD "$D/d.cc" -- 2>&1)" "d.cc:3:17: warning:"
assert_eq "--removed-arg" "$("$BIN" "$V" --removed-arg=-DD "$D/d.cc" -- -DD 2>&1)" ""
printf -- '%s\n--extra-arg=-DD\n' "$V" > "$D/rsp"
assert_contains "@parameter-file" "$("$BIN" "@$D/rsp" "$D/d.cc" 2>&1)" "d.cc:3:17: warning:"

# --fix refuses a file with compile errors unless --fix-errors.
printf 'struct B{virtual void f();};\nstruct C:B{void f();};\nint g( {\n' > "$D/bad.cc"
cp "$D/bad.cc" "$D/bad.orig"
assert_eq "compile error exit 1" "$(drv_rc "$BIN" "$V" --fix "$D/bad.cc" --)" 1
assert_eq "--fix leaves it alone" "$(cat "$D/bad.cc")" "$(cat "$D/bad.orig")"

# --export-fixes, as clang-tidy writes it.
printf '#define NULL 0\nint *p = NULL;\n' > "$D/e.cc"
"$BIN" "$C" --export-fixes="$D/fixes.yaml" "$D/e.cc" >/dev/null 2>&1 || true
out="$(cat "$D/fixes.yaml")"
assert_contains "export: name" "$out" "  - DiagnosticName:  modernize-use-nullptr"
assert_contains "export: offset" "$out" "      FileOffset:      24"
assert_contains "export: replacement" "$out" "          ReplacementText: nullptr"
assert_contains "export: level" "$out" "    Level:           Warning"

# Color, and -j with a header seen from two files.
out="$("$BIN" "$C" --use-color --header-filter= "$D/e.cc" 2>&1)"
assert_contains "--use-color" "$out" "$(printf '\033[0;1;35mwarning: \033[0m\033[1muse nullptr [modernize-use-nullptr]\033[0m')"
cp "$D/a.cc" "$D/a2.cc"
assert_eq "-j reports a shared header once" \
  "$("$BIN" "$C" -j2 "$D/a.cc" "$D/a2.cc" 2>/dev/null | grep -c '/a\.h:2:')" 1
