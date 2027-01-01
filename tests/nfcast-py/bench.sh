#!/usr/bin/env bash
# nfcast-py microbenchmarks (tests/nfcast-py/bench.cpp): builds the engine and bench with the host C++
# compiler ($CXX, default c++) and prints ops/s for the specialized hot paths. Not run by run.sh or CI:
# timings are for comparing builds on one machine.
cd "$(dirname "$0")/../.."
CXX=${CXX:-c++}
flags=(-std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -I lib/ast/py)
read -ra extra <<< "${NFCAST_PY_FLAGS:-}"; flags+=("${extra[@]}")
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
for f in lib/ast/py/*.cpp; do
  "$CXX" "${flags[@]}" -c "$f" -o "$tmp/$(basename "$f" .cpp).o" || exit 1
done
"$CXX" "${flags[@]}" tests/nfcast-py/bench.cpp "$tmp"/nfcast_py_*.o -o "$tmp/bench" || exit 1
"$tmp/bench"
