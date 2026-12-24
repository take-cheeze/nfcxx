#!/usr/bin/env bash
# tools/battlesim (playout battle simulators): the rules, the models and the search, optimized and under the sanitizers, and a
# short run of both programs. CXX picks the compiler (c++).
set -u
cd "$(dirname "$0")/../.." || exit 1
cxx=${CXX:-c++}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
fail=0
$cxx -std=c++17 -O2 -Wall -Wextra -Werror tests/battlesim/test.cpp -o "$tmp/test" -pthread & a=$!
$cxx -std=c++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all tests/battlesim/test.cpp -o "$tmp/san" -pthread & b=$!
for p in rpg2k nightreign; do $cxx -std=c++17 -O2 -Wall -Wextra -Werror tools/battlesim/${p}_main.cpp -o "$tmp/$p" -pthread || fail=1; done
wait $a || fail=1; wait $b || fail=1
[ $fail = 0 ] || { echo "FAIL  build"; exit 1; }
"$tmp/test" || fail=1
"$tmp/san" > "$tmp/log" 2>&1 && echo "ok    sanitizers" || { echo "FAIL  sanitizers"; head -30 "$tmp/log"; fail=1; }
for p in rpg2k nightreign; do "$tmp/$p" 4 40 > "$tmp/log" 2>&1 && echo "ok    $p" || { echo "FAIL  $p"; tail -5 "$tmp/log"; fail=1; }; done
exit $fail
