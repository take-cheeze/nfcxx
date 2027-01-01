#!/usr/bin/env bash
# CPU-only check of recursive device functions: recursion.cpp through the Path B front end and tools/pathb-ptx-emit, run
# by the ptx-interp interpreter, which gives each call of a recursive kernel its own registers and frame. When ptxas is
# there (CUDA_HOME), it also assembles the PTX. Needs the Path B harness (scripts/setup-pathb.sh); no GPU.
set -euo pipefail
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
[ -x "$root/build/pathb-ptx-emit" ] || ninja -C "$root/tools/pathb-ptx-emit" >/dev/null || exit 1
if [ ! -x "$root/build/pathb/cmake/bin/cpfe" ]; then echo "SKIP: gpu recursion: needs the Path B harness"; exit 0; fi
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

gcc -std=c11 -O2 -Wall -Wextra -Werror -pedantic -o "$out/ptxi" ptx-interp/ptxi.c
"$root/scripts/pathb-dump.rb" --ir --freestanding recursion.cpp > "$out/recursion.ir"
"$root/build/pathb-ptx-emit" --emit --kernel=k "$out/recursion.ir" > "$out/recursion.ptx"
ptxas=${CUDA_HOME:-/usr/local/cuda}/bin/ptxas
if [ -x "$ptxas" ]; then "$ptxas" -arch=sm_75 "$out/recursion.ptx" -o "$out/recursion.cubin"; fi

# the expected values, computed by the same source on the host
cat > "$out/host.cpp" <<HOST
#include <cstdio>
static unsigned lane;
extern "C" unsigned __nfcxx_tid_x(void) { return lane; }
#include "$PWD/recursion.cpp"
int main() {
  int out[64] = {0};
  for (lane = 0; lane < 64; lane++) k(out, 60);
  for (int v : out) printf("%d\n", v);
}
HOST
g++ -std=c++17 -O1 -o "$out/host" "$out/host.cpp"
"$out/host" > "$out/want"

run() { "$out/ptxi" "$1" k --grid 1 --block 64 ptr:64 s32:60 --dump 0; }
fail=0
if run "$out/recursion.ptx" > "$out/got" && diff -q "$out/want" "$out/got" >/dev/null; then
  echo "recursion: ok (60 lanes: two self calls, a mutual pair, a struct result)"
else
  diff "$out/want" "$out/got" | head; echo "recursion: FAIL"; fail=1
fi
# The same after the IR passes: they must not inline one function of a cycle into another (without that, a recursive
# descent parser's IR grows without bound), so even still calls odd and not itself.
ruby "$root/scripts/pathb-ir-opt.rb" --inline --sroa --device-module "$out/recursion.ir" > "$out/opt.ir"
even=$(grep '^(function "even"' "$out/opt.ir")
"$root/build/pathb-ptx-emit" --emit --kernel=k "$out/opt.ir" > "$out/opt.ptx"
if grep -q '&"odd"' <<<"$even" && ! grep -q '&"even"' <<<"$even" && run "$out/opt.ptx" | diff -q "$out/want" - >/dev/null; then
  echo "after the IR passes: ok"
else
  echo "after the IR passes: FAIL"; fail=1
fi
# Without the emitter's inlining, and one level deep: the same values.
for opt in --inline=off --inline-depth=1; do
  "$root/build/pathb-ptx-emit" --emit $opt --checks=off --kernel=k "$out/recursion.ir" > "$out/less.ptx"
  if run "$out/less.ptx" | diff -q "$out/want" - >/dev/null; then echo "$opt: ok"; else echo "$opt: FAIL"; fail=1; fi
done
# a mutant (fib's second call takes x - 1) must be caught
sed 's/sub\.s32 \(%r[0-9]*\), \(%r[0-9]*\), 2;/sub.s32 \1, \2, 1;/' "$out/recursion.ptx" > "$out/mut.ptx"
if cmp -s "$out/recursion.ptx" "$out/mut.ptx"; then echo "mutant: FAIL (nothing changed)"; fail=1
elif run "$out/mut.ptx" > "$out/mgot" 2>/dev/null && diff -q "$out/want" "$out/mgot" >/dev/null; then echo "mutant: FAIL (not caught)"; fail=1
else echo "mutant: caught"; fi
exit $fail
