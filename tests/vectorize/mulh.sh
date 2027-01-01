#!/usr/bin/env bash
# The vectors of high halves of products (tests/vectorize/mulh.c): the same answer as the scalar loops of gcc, with SSE2 and AVX2,
# and pmulhw where both factors have 16 bits, or a value of 16 bits is divided by a constant.
cd "$(dirname "$0")/../.."
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
  echo "tests/vectorize/mulh: skipped (amd64 Linux only)"; exit 0
fi
fail=0; tmp=$(mktemp -d); trap 'rm -rf "${tmp:?}"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error
src=tests/vectorize/mulh.c
gcc -O1 -fno-tree-vectorize "$src" -o "$tmp/gcc" && want=$("$tmp/gcc") || { echo "FAIL gcc build"; exit 1; }
one() {
  local name=$1 got; shift
  ./nfcc -O2 "$@" "$src" -o "$tmp/$name" 2>"$tmp/$name.log" || { echo "FAIL $name: build"; tail -5 "$tmp/$name.log"; fail=1; return; }
  got=$("$tmp/$name")
  [ "$got" = "$want" ] || { echo "FAIL $name: $got, not $want"; fail=1; return; }
  echo "ok   $name"
}
one plain -fno-tree-vectorize
one sse2
if grep -qw avx2 /proc/cpuinfo; then one avx2 -mavx2; one native -march=native; fi
# (the divisions: pmulhuw, and a call of idiv or div for none)
./nfcc -O2 -mavx2 -fopt-info-vec -c "$src" -o "$tmp/mulh.o" 2> "$tmp/vec.log"
for f in d3 d7 d49 d49u d641; do
  grep -q " $f: loop vectorized" "$tmp/vec.log" || { echo "FAIL $f: not vectorized"; fail=1; }
done
# (ss, sk, ks and the two of sum)
./nfcc -O2 -S "$src" -o "$tmp/mulh.s"
n=$(grep -c 'pmulhw' "$tmp/mulh.s")
[ "$n" -ge 5 ] && echo "ok   pmulhw" || { echo "FAIL pmulhw: $n of them, not 5"; fail=1; }
exit $fail
