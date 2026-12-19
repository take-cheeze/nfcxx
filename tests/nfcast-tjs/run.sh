#!/usr/bin/env bash
# nfcast-tjs skeleton build (M0). Mirrors nfcast-py's run.sh shape.
cd "$(dirname "$0")/../.."
CXX=${CXX:-c++}
flags=(-std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -I lib/ast/tjs)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
"$CXX" "${flags[@]}" -c lib/ast/tjs/nfcast_tjs.cpp -o "$tmp/nfcast_tjs.o" 2>&1
if [ $? -ne 0 ]; then echo "FAIL build"; exit 1; fi
"$CXX" "${flags[@]}" tests/nfcast-tjs/driver.cpp "$tmp/nfcast_tjs.o" -o "$tmp/driver" 2>&1
if [ $? -ne 0 ]; then echo "FAIL link"; cat "$tmp"/*.o 2>/dev/null; exit 1; fi
"$tmp/driver" && echo "PASS nfcast-tjs (M0 skeleton)"
