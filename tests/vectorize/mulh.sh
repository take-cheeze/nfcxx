#!/usr/bin/env bash
# The vectors of high halves of products (tests/vectorize/mulh.c): the same answer as the scalar loops of gcc, with SSE2 and AVX2,
# and pmulhw where both factors have 16 bits.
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
if grep -qw avx2 /proc/cpuinfo; then one avx2 -mavx2; fi
# (ss, sk, ks and the two of sum)
./nfcc -O2 -S "$src" -o "$tmp/mulh.s"
n=$(grep -c 'pmulhw' "$tmp/mulh.s")
[ "$n" -ge 5 ] && echo "ok   pmulhw" || { echo "FAIL pmulhw: $n of them, not 5"; fail=1; }
exit $fail
