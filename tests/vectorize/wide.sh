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
[ "$n" -ge 29 ] || { echo "FAIL avx2: $n loops vectorized, not 29"; grep 'not vectorized' "$tmp/avx2.log" | head; fail=1; }
objdump -d "$tmp/avx2" | grep -q vpmuldq || { echo "FAIL avx2: no vpmuldq"; fail=1; }
# a load into 64 bits says what its value can be, so a product of two loaded ones is one instruction, not three with shifts
# (the loops of wide.c break a choice by the wrong sign: ss, uu, su, uk)
printf '%s\n' '#include <stdint.h>' 'void f(int64_t *restrict d, const int32_t *a, const uint8_t *b, int n) {' \
  '  for (int i = 0; i < n; i++) d[i] = (int64_t)a[i] * (int64_t)b[i]; }' > "$tmp/loaded.c"
if ./nfcc -O2 -mavx2 -S "$tmp/loaded.c" -o "$tmp/loaded.s" && grep -q vpmul "$tmp/loaded.s" && ! grep -q vpsllq "$tmp/loaded.s"; then echo "ok   loaded"
else echo "FAIL loaded: a product of loaded 32-bit values is not one instruction"; fail=1; fi
# AVX2 has no shift with a sign of 64 bits (it takes a shift, an xor and a subtraction): where only the low 32 bits of the result are
# read, the shift without one does; where the result is extended from 32 bits again and fits them, there is nothing to take apart
printf '%s\n' '#include <stdint.h>' 'void f(int32_t *restrict d, const int64_t *p, int n) {' \
  '  for (int i = 0; i < n; i++) d[i] = (int32_t)((uint32_t)(p[i] >> 24) + 540u); }' > "$tmp/low.c"
if ./nfcc -O2 -mavx2 -S "$tmp/low.c" -o "$tmp/low.s" && grep -q 'vpsrlq' "$tmp/low.s" && ! grep -q vpsubq "$tmp/low.s"; then echo "ok   low"
else echo "FAIL low: a shift with a sign that is only read for its low bits"; fail=1; fi
printf '%s\n' '#include <stdint.h>' 'void f(int64_t *restrict d, const int64_t *p, int n) {' \
  '  for (int i = 0; i < n; i++) d[i] = (int64_t)(int32_t)(p[i] >> 32) * -3; }' > "$tmp/kept.c"
if ./nfcc -O2 -mavx2 -S "$tmp/kept.c" -o "$tmp/kept.s" && grep -q 'vpmuldq' "$tmp/kept.s" && ! grep -q vpmovsxdq "$tmp/kept.s"; then echo "ok   kept"
else echo "FAIL kept: an extension of what already is extended"; fail=1; fi
if grep -qw avx512dq /proc/cpuinfo && grep -qw avx512vl /proc/cpuinfo; then
  one native yes -march=native
  one no-dq no -march=native -mno-avx512dq
fi
exit $fail
