#!/usr/bin/env bash
# The vectors of 64-bit products and signed shifts (tests/vectorize/wide.c): the same answer as the scalar loops and as gcc,
# with AVX2 (vpmuldq, vpmuludq, or three of the latter) and with AVX-512 (vpmullq, vpsraq).
cd "$(dirname "$0")/../.."
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
  echo "tests/vectorize/wide: skipped (amd64 Linux only)"; exit 0
fi
grep -qw avx2 /proc/cpuinfo || { echo "tests/vectorize/wide: skipped (no AVX2)"; exit 0; }
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error
src=tests/vectorize/wide.c
gcc -O1 -fno-tree-vectorize "$src" -o "$tmp/gcc" && want=$("$tmp/gcc") || { echo "FAIL gcc build"; exit 1; }
# one NAME WIDE OPTIONS...: WIDE: yes if vpmullq or vpsraq are to be there
one() {
  local name=$1 wide=$2 got; shift 2
  ./nfcc -O2 "$@" -fopt-info-vec-all "$src" -o "$tmp/$name" 2>"$tmp/$name.log" || { echo "FAIL $name: build"; tail -5 "$tmp/$name.log"; fail=1; return; }
  got=$("$tmp/$name")
  [ "$got" = "$want" ] || { echo "FAIL $name: $got, not $want"; fail=1; return; }
  if objdump -d "$tmp/$name" | grep -q 'vpmullq\|vpsraq'; then [ "$wide" = yes ] || { echo "FAIL $name: an AVX-512 instruction"; fail=1; return; }
  else [ "$wide" = no ] || { echo "FAIL $name: no vpmullq, vpsraq"; fail=1; return; }; fi
  echo "ok   $name"
}
one plain no -fno-tree-vectorize
one avx2 no -mavx2
# each of the loops is made of vectors
n=$(grep -c 'loop vectorized: 4 elements in 32 bytes' "$tmp/avx2.log")
[ "$n" -ge 21 ] || { echo "FAIL avx2: $n loops vectorized, not 21"; grep 'not vectorized' "$tmp/avx2.log" | head; fail=1; }
objdump -d "$tmp/avx2" | grep -q vpmuldq || { echo "FAIL avx2: no vpmuldq"; fail=1; }
if grep -qw avx512dq /proc/cpuinfo && grep -qw avx512vl /proc/cpuinfo; then
  one native yes -march=native
  one no-dq no -march=native -mno-avx512dq
fi
exit $fail
