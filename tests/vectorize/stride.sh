#!/usr/bin/env bash
# Bytes at every second, third or fourth place, bytes and halves read backwards, very many arrays, fmin and fmax of quotients, a long loop that reads before it writes (tests/vectorize/stride.c): vectors, and
# the answers of gcc's scalar loops.
cd "$(dirname "$0")/../.."
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
  echo "tests/vectorize/stride: skipped (amd64 Linux only)"; exit 0
fi
grep -qw avx2 /proc/cpuinfo || { echo "tests/vectorize/stride: skipped (no AVX2)"; exit 0; }
fail=0; tmp=$(mktemp -d); trap 'rm -rf "${tmp:?}"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error
src=tests/vectorize/stride.c
gcc -O1 -fno-tree-vectorize -ffp-contract=off "$src" -o "$tmp/gcc" -lm && want=$("$tmp/gcc") || { echo "FAIL gcc build"; exit 1; }
for o in "-fno-tree-vectorize" "" "-mavx2"; do
  name=${o:-sse2}
  ./nfcc -O2 $o -fno-math-errno -fopt-info-vec-all "$src" -o "$tmp/p" -lm 2>"$tmp/log" || { echo "FAIL $name: build"; tail -5 "$tmp/log"; fail=1; continue; }
  got=$("$tmp/p")
  if [ "$got" = "$want" ]; then echo "ok   $name"; else echo "FAIL $name: $got, not $want"; fail=1; fi
done
# (of the last build, -mavx2)
for f in split3 swap3 join3 join2 one3 one2 two3 signed3 words3 over3 split4 join4 one4 two4 over4 quot sum64 back1 back2 backmix back3 late; do
  grep -q "$f: .*loop vectorized" "$tmp/log" || { echo "FAIL $f: not vectorized"; grep "$f:" "$tmp/log" | head -3; fail=1; }
done
grep -q "holes3: .*loop vectorized" "$tmp/log" && { echo "FAIL holes3: vectorized, though what is between must not be written"; fail=1; }
grep -q "holes4: .*loop vectorized" "$tmp/log" && { echo "FAIL holes4: vectorized, though what is between must not be written"; fail=1; }
exit $fail
