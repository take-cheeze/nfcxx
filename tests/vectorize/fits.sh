#!/usr/bin/env bash
# Extensions that are identities and those that are not (tests/vectorize/fits.c): the answers of gcc's scalar loops.
cd "$(dirname "$0")/../.."
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
  echo "tests/vectorize/fits: skipped (amd64 Linux only)"; exit 0
fi
grep -qw avx2 /proc/cpuinfo || { echo "tests/vectorize/fits: skipped (no AVX2)"; exit 0; }
fail=0; tmp=$(mktemp -d); trap 'rm -rf "${tmp:?}"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error
src=tests/vectorize/fits.c
gcc -O1 -fno-tree-vectorize "$src" -o "$tmp/gcc" && want=$("$tmp/gcc") || { echo "FAIL gcc build"; exit 1; }
for o in "-fno-tree-vectorize" "" "-mavx2"; do
  name=${o:-sse2}
  ./nfcc -O2 $o -fopt-info-vec-all "$src" -o "$tmp/p" 2>"$tmp/log" || { echo "FAIL $name: build"; tail -5 "$tmp/log"; fail=1; continue; }
  got=$("$tmp/p")
  if [ "$got" = "$want" ]; then echo "ok   $name"; else echo "FAIL $name: $got, not $want"; fail=1; fi
done
# (of the last build, -mavx2)
for f in pick wraps sign twice choose; do
  grep -q "$f: .*loop vectorized" "$tmp/log" || { echo "FAIL $f: not vectorized"; grep "$f:" "$tmp/log" | head -3; fail=1; }
done
exit $fail
