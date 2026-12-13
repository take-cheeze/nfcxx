#!/usr/bin/env bash
# -fborrowck (the driver's flag; scripts/pathb-cc.rb --borrow-gate, docs/notes/pathb-borrowck.md, "Driver").
# The checker runs before each Path B compile and ends the build on a lifetime error; a refused construct is a note,
# and the program is built unchecked. Without the flag nothing changes. The compile cache refuses the flag.
set -euo pipefail
cd "$(dirname "$0")/../.."
nfcxx=./nfcxx
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cases=tests/borrowck/cases
fail=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; fail=1; }

# 1. A clean program builds with the flag and runs.
if $nfcxx -fborrowck "$cases/ok.cpp" -o "$tmp/ok" 2>"$tmp/err" && "$tmp/ok"; then ok "clean program builds and runs"; else bad "clean program"; cat "$tmp/err"; fi

# 2. A dangling pointer fails the build, with the checker's diagnostic naming the variable.
if $nfcxx -fborrowck "$cases/dangle.cpp" -o "$tmp/dangle" 2>"$tmp/err"; then bad "dangling pointer was built"
elif grep -q 'use-after-scope: x' "$tmp/err"; then ok "dangling pointer fails the build (use-after-scope)"; else bad "dangling pointer: no diagnostic"; cat "$tmp/err"; fi

# 3. An uninitialized read (undefined by the spec) is a warning: the program builds, and the warning names it.
if $nfcxx -fborrowck "$cases/uninit.cpp" -o "$tmp/uninit" 2>"$tmp/err" && grep -q 'indeterminate read' "$tmp/err" && grep -q 'uninitialized: x' "$tmp/err"; then
  ok "uninitialized read is a warning and the program builds"
else bad "uninitialized read: no warning"; cat "$tmp/err"; fi

# 4. The same dangling pointer builds without the flag (unchanged behaviour), and -fno-borrowck builds it too.
if $nfcxx "$cases/dangle.cpp" -o "$tmp/dangle_off" 2>/dev/null && $nfcxx -fno-borrowck "$cases/dangle.cpp" -o "$tmp/dangle_no" 2>/dev/null; then
  ok "without the flag, and with -fno-borrowck, the program builds"
else bad "default build of dangle.cpp failed"; fi

# 5. The -c route checks each compile: the separate object fails, the program with no error builds.
if $nfcxx -fborrowck -c "$cases/dangle.cpp" -o "$tmp/dangle.o" 2>"$tmp/err"; then bad "-c of dangling pointer was built"
elif grep -q 'borrow check error' "$tmp/err"; then ok "-c route fails on a lifetime error"; else bad "-c route: no diagnostic"; cat "$tmp/err"; fi
if $nfcxx -fborrowck -c "$cases/ok.cpp" -o "$tmp/ok.o" 2>/dev/null && $nfcxx "$tmp/ok.o" -o "$tmp/ok2" && "$tmp/ok2"; then
  ok "-c route builds a clean object that links and runs"
else bad "-c route: clean object"; fi

# 6. A construct the checker refuses is a note, and the program is built unchecked.
if $nfcxx -fborrowck "$cases/refused.cpp" "$cases/callee.cpp" -o "$tmp/refused" 2>"$tmp/err" && "$tmp/refused"; then
  grep -q 'borrow check not run (refused)' "$tmp/err" && ok "refused construct is a note and the program builds" \
    || bad "refused construct: no note"
else bad "refused construct did not build"; cat "$tmp/err"; fi

# 7. The compile cache refuses the flag, since a cached object would not be checked.
if $nfcxx -fborrowck --cache="$tmp/cache" "$cases/ok.cpp" -o "$tmp/cached" 2>"$tmp/err"; then bad "--cache accepted -fborrowck"
elif grep -q 'not run with the compile cache' "$tmp/err"; then ok "the compile cache refuses -fborrowck"; else bad "cache refusal: no message"; cat "$tmp/err"; fi

if [ "$fail" = 0 ]; then echo "borrowck: all checks passed"; else echo "borrowck: FAILED"; exit 1; fi
