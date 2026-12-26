#!/usr/bin/env bash
# The bits of signaling_NaN() and of NaNs with a payload, in code and in static data: what the host's g++ makes of them.
cd "$(dirname "$0")" || exit 1
root=$PWD/../.. fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export NFCXX_PATHB_FALLBACK=none
g++ nan.cpp -o "$tmp/want" && "$tmp/want" > "$tmp/want.txt" || exit 1
for f in -O0 -O2 "-O2 -flto" "-O2 -fPIC"; do
  if "$root/nfcxx" $f nan.cpp -o "$tmp/t" 2> "$tmp/log" && "$tmp/t" > "$tmp/got.txt" && diff "$tmp/want.txt" "$tmp/got.txt"; then echo "ok   $f"
  else echo "FAIL $f"; tail -5 "$tmp/log"; fail=1; fi
done
exit $fail
