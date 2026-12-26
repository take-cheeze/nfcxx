#!/usr/bin/env bash
# __PRETTY_FUNCTION__ (pretty.cpp, be/nfcxx_pretty.h): the text of the host's g++, line by line
cd "$(dirname "$0")" || exit 1
root=$PWD/../.. fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=none
for std in c++17 c++20; do
  g++ -std=$std -w pretty.cpp -o "$tmp/g" && "$tmp/g" > "$tmp/want" || exit 1
  if "$root/nfcxx" -std=$std pretty.cpp -o "$tmp/t" 2> "$tmp/log" && "$tmp/t" > "$tmp/got" && diff "$tmp/want" "$tmp/got" > "$tmp/log"
  then echo "ok   -std=$std ($(wc -l < "$tmp/want") lines)"
  else echo "FAIL -std=$std"; head -20 "$tmp/log"; fail=1; fi
done
exit $fail
