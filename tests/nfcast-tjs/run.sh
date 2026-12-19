#!/usr/bin/env bash
# nfcast-tjs (M1 lexer + M2 parser + M3 compiler + M4 VM): build and run.
cd "$(dirname "$0")/../.."
CXX=${CXX:-c++}
flags=(-std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -I lib/ast/tjs)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
for f in lib/ast/tjs/nfcast_tjs.cpp lib/ast/tjs/nfcast_tjs_lex.cpp lib/ast/tjs/nfcast_tjs_parse.cpp lib/ast/tjs/nfcast_tjs_compile.cpp lib/ast/tjs/nfcast_tjs_vm.cpp; do
  o=$tmp/$(basename "$f" .cpp).o
  "$CXX" "${flags[@]}" -c "$f" -o "$o" 2>"$o.log"
  if [ $? -ne 0 ]; then echo "FAIL build ($f)"; cat "$o.log" | head -20; exit 1; fi
done
"$CXX" "${flags[@]}" tests/nfcast-tjs/driver.cpp "$tmp"/*.o -o "$tmp/driver" 2>&1
if [ $? -ne 0 ]; then echo "FAIL link"; exit 1; fi
"$tmp/driver" && echo "PASS nfcast-tjs (M1 lexer + M2 parser + M3 compiler + M4 VM)"
