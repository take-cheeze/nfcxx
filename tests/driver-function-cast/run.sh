#!/usr/bin/env bash
# Casts of functions to references to functions (cast.cpp): the output of the host's g++
cd "$(dirname "$0")" || exit 1
root=$PWD/../.. fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=none
want=$(g++ -std=c++17 -w cast.cpp -o "$tmp/g" && "$tmp/g") || exit 1
for f in -O0 -O2 "-O2 -flto" "-O2 -fPIC"; do
  if got=$("$root/nfcxx" -std=c++17 $f cast.cpp -o "$tmp/t" 2> "$tmp/log" && "$tmp/t") && [ "$got" = "$want" ]; then echo "ok   $f"
  else echo "FAIL $f: '$got', not '$want'"; tail -5 "$tmp/log"; fail=1; fi
done
exit $fail
