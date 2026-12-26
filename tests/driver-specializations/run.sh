#!/usr/bin/env bash
# An explicit specialization that is not inline, and an explicit instantiation, are definitions for the whole program: a unit that does not use
# them has them too (define.cpp; use.cpp is another unit). They were dropped as unused copies of a template are.
cd "$(dirname "$0")" || exit 1
root=$PWD/../.. fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export NFCXX_PATHB_FALLBACK=none
for f in -O0 -O2 "-O2 -flto" "-O2 -fPIC" "--backend=gcc"; do
  got=$("$root/nfcxx" $f use.cpp define.cpp -o "$tmp/t" 2> "$tmp/log" && "$tmp/t")
  if [ "$got" = "1 4 5 3" ]; then echo "ok   $f"; else echo "FAIL $f"; echo "$got"; tail -5 "$tmp/log"; fail=1; fi
done
# strong ones: another definition is an error and not silently the other one
"$root/nfcxx" -O2 -c define.cpp -o "$tmp/d.o" && nm "$tmp/d.o" | grep -q ' T _Z1hIiET_i$' && nm "$tmp/d.o" | grep -q ' D _ZN1SIiE1vE$' &&
  echo "ok   strong symbols" || { echo "FAIL strong symbols"; nm "$tmp/d.o"; fail=1; }
exit $fail
