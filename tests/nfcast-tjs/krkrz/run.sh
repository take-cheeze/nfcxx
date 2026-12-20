#!/usr/bin/env bash
# Run selected krkrz/test_scripts TJS2 cases against nfcast-tjs.
# Clones krkrz/test_scripts if KRKRZ_TEST_SCRIPTS is not set.
set -euo pipefail
cd "$(dirname "$0")/../../.."

CXX=${CXX:-c++}
flags=(-std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -I lib/ast/tjs)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT

for f in lib/ast/tjs/nfcast_tjs.cpp lib/ast/tjs/nfcast_tjs_lex.cpp lib/ast/tjs/nfcast_tjs_parse.cpp lib/ast/tjs/nfcast_tjs_compile.cpp lib/ast/tjs/nfcast_tjs_vm.cpp; do
  o=$tmp/$(basename "$f" .cpp).o
  "$CXX" "${flags[@]}" -c "$f" -o "$o" 2>"$o.log" || { echo "FAIL build ($f)"; tail -20 "$o.log"; exit 1; }
done
"$CXX" "${flags[@]}" tests/nfcast-tjs/krkrz/run_file.cpp "$tmp"/*.o -o "$tmp/run_file"

if [ -z "${KRKRZ_TEST_SCRIPTS:-}" ]; then
  KRKRZ_TEST_SCRIPTS="$tmp/test_scripts"
  git clone --depth=1 https://github.com/krkrz/test_scripts.git "$KRKRZ_TEST_SCRIPTS" >/dev/null 2>&1
fi

# Cases that currently pass cleanly (no "faild:" / "ERROR:" output, exit 0).
# Expand as nfcast-tjs semantics improve.
cases=(
  tjs2/test_variant.tjs
  tjs2/test_function.tjs
  tjs2/test_misc.tjs
  tjs2/test_with.tjs
  tjs2/test_real_format.tjs
  tjs2/test_string.tjs
  tjs2/test_class.tjs
  tjs2/test.tjs
  in_operator/test_in.tjs
  issue226/TestClass.tjs
  issue226/TestForSyntax.tjs
  issue226/startup.tjs
)

pass=0
fail=0
for rel in "${cases[@]}"; do
  f="$KRKRZ_TEST_SCRIPTS/$rel"
  if [ ! -f "$f" ]; then
    echo "SKIP missing $rel"
    continue
  fi
  out=$("$tmp/run_file" "$f" 2>&1) || { echo "FAIL $rel (exit $?)"; echo "$out" | tail -20; fail=$((fail+1)); continue; }
  bad=$(echo "$out" | grep -c "faild:\|ERROR:" || true)
  if [ "$bad" -gt 0 ]; then
    echo "FAIL $rel ($bad failure markers)"
    echo "$out" | grep "faild:\|ERROR:" | head -10
    fail=$((fail+1))
  else
    echo "ok $rel"
    pass=$((pass+1))
  fi
done

echo "krkrz-tjs2: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
