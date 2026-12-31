#!/usr/bin/env bash
# Loops with 64-bit arithmetic, and of bytes, halves and words (tests/vectorize/zmm.c): zmm registers with -mprefer-vector-width=512,
# and the answers of gcc's scalar loops.
cd "$(dirname "$0")/../.."
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
  echo "tests/vectorize/zmm: skipped (amd64 Linux only)"; exit 0
fi
grep -qw avx512dq /proc/cpuinfo && grep -qw avx512vl /proc/cpuinfo || { echo "tests/vectorize/zmm: skipped (no AVX-512 DQ and VL)"; exit 0; }
fail=0; tmp=$(mktemp -d); trap 'rm -rf "${tmp:?}"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error
src=tests/vectorize/zmm.c
gcc -O1 -fno-tree-vectorize "$src" -o "$tmp/gcc" && want=$("$tmp/gcc") || { echo "FAIL gcc build"; exit 1; }
avx512="-mavx512dq -mavx512vl"
bw=; grep -qw avx512bw /proc/cpuinfo && bw=-mavx512bw
for o in "-mavx2" "$avx512" "$avx512 -mprefer-vector-width=512" ${bw:+"$avx512 $bw -mprefer-vector-width=512"}; do
  ./nfcc -O2 -fno-math-errno $o -fopt-info-vec-all "$src" -o "$tmp/p" 2>"$tmp/log" || { echo "FAIL $o: build"; tail -5 "$tmp/log"; fail=1; continue; }
  got=$("$tmp/p")
  if [ "$got" = "$want" ]; then echo "ok   $o"; else echo "FAIL $o: $got, not $want"; fail=1; fi
  if [ "$o" = "$avx512 -mprefer-vector-width=512" ]; then
    for f in octets halves words; do
      grep -q "$f: .*64 bytes" "$tmp/log" && { echo "FAIL $o: $f in zmm without AVX-512 BW"; fail=1; }
    done
  fi
  case "$o" in
    *width=512) ;;
    *) grep -q "64 bytes" "$tmp/log" && { echo "FAIL $o: zmm, though not asked for"; fail=1; } ;;
  esac
done
# (of the last build, with zmm)
for f in scale mix high; do
  grep -q "$f: .*loop vectorized: 8 elements in 64 bytes" "$tmp/log" || { echo "FAIL $f: not in 64 bytes"; grep "$f:" "$tmp/log" | head -3; fail=1; }
done
if [ -n "$bw" ]; then
  for f in "octets: 64" "halves: 32" "words: 16"; do
    grep -q "${f%:*}: .*loop vectorized: ${f#*: } elements in 64 bytes" "$tmp/log" || { echo "FAIL ${f%:*}: not ${f#*: } elements in 64 bytes"; grep "${f%:*}:" "$tmp/log" | head -3; fail=1; }
  done
fi
# (floats stay in 32 bytes)
if [ -n "$bw" ]; then grep -q "reals: .*64 bytes" "$tmp/log" && { echo "FAIL reals: in 64 bytes"; fail=1; }; fi
for f in whole sum; do
  grep -q "$f: .*64 bytes" "$tmp/log" && { echo "FAIL $f: in 64 bytes, though it must not be"; fail=1; }
done
exit $fail
