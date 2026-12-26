#!/usr/bin/env bash
# The 16-bit floating types: the output of each program is that of the host's g++, bit for bit. A g++ without them: skipped.
cd "$(dirname "$0")" || exit 1
root=$PWD/../.. fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=none
check() { # NAME FILE FLAGS...
  local name=$1 file=$2; shift 2
  if ! g++ -std=c++23 -w "$@" "$file" -o "$tmp/g" 2>/dev/null; then echo "skip $name (g++ does not have it)"; return; fi
  "$tmp/g" > "$tmp/want"
  if "$root/nfcxx" -std=c++23 "$@" "$file" -o "$tmp/t" 2> "$tmp/log" && "$tmp/t" > "$tmp/got" && diff "$tmp/want" "$tmp/got" > "$tmp/log"
  then echo "ok   $name"; else echo "FAIL $name"; head -20 "$tmp/log"; fail=1; fi
}
check "std::bfloat16_t" bfloat16.cpp
check "std::bfloat16_t: classes" classes.cpp -DTYPE=std::bfloat16_t
check "std::float16_t: classes" classes.cpp -DTYPE=std::float16_t
check "<format>, std::float32_t" format.cpp
exit $fail
