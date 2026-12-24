#!/usr/bin/env bash
# tools/battlesim (playout battle simulators): the rules, the models and the search, optimized and under the sanitizers, and a
# short run of both programs, and the Ruby port against the C++ one. CXX picks the compiler (c++).
set -u
cd "$(dirname "$0")/../.." || exit 1
cxx=${CXX:-c++}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
fail=0
$cxx -std=c++17 -O2 -Wall -Wextra -Werror tests/battlesim/test.cpp -o "$tmp/test" -pthread & a=$!
$cxx -std=c++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all tests/battlesim/test.cpp -o "$tmp/san" -pthread & b=$!
for p in rpg2k nightreign; do $cxx -std=c++17 -O2 -Wall -Wextra -Werror tools/battlesim/${p}_main.cpp -o "$tmp/$p" -pthread || fail=1; done
$cxx -std=c++17 -O2 -Wall -Wextra -Werror -DBATTLESIM_XORSHIFT32 tools/battlesim/rpg2k_bench.cpp -o "$tmp/bench" || fail=1
wait $a || fail=1; wait $b || fail=1
[ $fail = 0 ] || { echo "FAIL  build"; exit 1; }
"$tmp/test" || fail=1
"$tmp/san" > "$tmp/log" 2>&1 && echo "ok    sanitizers" || { echo "FAIL  sanitizers"; head -30 "$tmp/log"; fail=1; }
short() { "$tmp/$1" "${@:2}" > "$tmp/log" 2>&1 && echo "ok    $1" || { echo "FAIL  $1"; tail -5 "$tmp/log"; fail=1; }; }
short rpg2k --battles 4 --playouts 40
short nightreign 4 40
# rpg2k.rb plays the same battles: the checksum covers turns, HP and result of each. RUBY_RUN='scripts/mrbbc-run' tests the compiled one.
${RUBY_RUN:-ruby} tools/battlesim/rpg2k.rb 500 2> "$tmp/log" > "$tmp/rb"; "$tmp/bench" 500 2> /dev/null > "$tmp/cc"
[ -s "$tmp/cc" ] && cmp -s "$tmp/rb" "$tmp/cc" && echo "ok    rpg2k.rb" || { echo "FAIL  rpg2k.rb: $(cat "$tmp/rb") in Ruby, $(cat "$tmp/cc") in C++"; tail -5 "$tmp/log"; fail=1; }
exit $fail
