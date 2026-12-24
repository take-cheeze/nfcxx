#!/bin/bash
# tools/x64cg, Path B's own code generator for x86-64 Linux (docs/notes/pathb-x64cg.md): QBE's tests and those in cases/
# through it; random functions (fuzz.rb), whose results have to be QBE's; random
# signatures (abi.rb), whose callers and callees are QBE's and the C compiler's too; a module of which QBE gets a part; and the
# driver's switch, NFCXX_PATHB_CODEGEN=x64, with and without -g.
#   tests/pathb-x64cg/run.sh   (X64CG_FUZZ: random programs of 8 functions, default 200; X64CG_SEED; JOBS)
cd "$(dirname "$0")/../.." || exit 1
repo=$PWD
[ "$(uname -sm)" = "Linux x86_64" ] || { echo "pathb-x64cg: skipped (needs x86-64 Linux)"; exit 0; }
[ -x build/qbe/qbe ] || { echo "pathb-x64cg: skipped (needs scripts/setup-qbe.sh)"; exit 0; }
cg=$(ruby scripts/x64cg.rb) || exit 1
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
jobs=${JOBS:-$(nproc)}
fail=0
result() { # NAME LOG: ok when the log has no line that starts with FAIL
  if grep -q '^FAIL' "$2"; then grep -A12 '^FAIL' "$2" | head -40; echo "FAIL $1"; fail=1
  else echo "ok $1: $(grep -c '^ok' "$2") pass"; fi
}
export repo work cg
# (a function that fails, and is not one that the tool refuses, is an error)
printf '#!/bin/sh\nNFCXX_X64CG=strict exec "%s" "--qbe=%s/build/qbe/qbe" "$@"\n' "$cg" "$repo" > "$work/x64cg"
chmod +x "$work/x64cg"

# QBE's test script writes to one place in /tmp: each test gets its own
sed -e 's|^dir=.*|dir=$repo/3rd/qbe/tools|' -e 's|^tmp=.*|tmp=$TMPDIR/qbe|' 3rd/qbe/tools/test.sh > "$work/test.sh"
ssa() {
  TMPDIR=$(mktemp -d "$work/t.XXXXXX"); export TMPDIR
  if out=$(cd "$repo/3rd/qbe" && bin=$work/x64cg timeout 60 sh "$work/test.sh" "$1" 2>&1); then echo "ok $1"
  else printf 'FAIL %s\n%s\n' "$1" "$out"; fi
  rm -rf "$TMPDIR"
}
export -f ssa
ls "$repo"/3rd/qbe/test/[!_]*.ssa "$repo"/tests/pathb-x64cg/cases/*.ssa |
  xargs -P "$jobs" -I{} bash -c 'ssa "$1" > "$(mktemp "$work/ssa.XXXXXX")"' _ {}
cat "$work"/ssa.* > "$work/ssa"; result "QBE's tests and cases/" "$work/ssa"

fuzz() {
  local p=$work/f$1
  ruby tests/pathb-x64cg/fuzz.rb "$1" 8 "$p" && build/qbe/qbe -o "$p.q.s" "$p.il" && "$work/x64cg" -o "$p.x.s" "$p.il" &&
    cc -w -no-pie -o "$p.q" "$p.c" "$p.q.s" -lstdc++ && cc -w -no-pie -o "$p.x" "$p.c" "$p.x.s" -lstdc++ || { echo "FAIL seed $1"; return; }
  timeout 20 "$p.q" > "$p.qo"; echo "status $?" >> "$p.qo"
  timeout 20 "$p.x" > "$p.xo"; echo "status $?" >> "$p.xo"
  if cmp -s "$p.qo" "$p.xo"; then echo "ok seed $1"; else echo "FAIL seed $1"; diff "$p.qo" "$p.xo" | head -6; fi
  rm -f "$p".*
}
export -f fuzz
from=${X64CG_SEED:-1}
seq "$from" $((from + ${X64CG_FUZZ:-200} - 1)) |
  xargs -P "$jobs" -I{} bash -c 'fuzz "$1" > "$work/fuzz.$1" 2>&1' _ {}
cat "$work"/fuzz.* > "$work/fuzz"; result "random functions" "$work/fuzz"

# the calling convention: the same signatures compiled by this, by QBE and by the C compiler, which call each other
abi() {
  local p=$work/a$1 x
  ruby tests/pathb-x64cg/abi.rb "$1" 10 "$p" && "$work/x64cg" -o "$p.x1.s" "$p.il" && "$work/x64cg" -o "$p.x2.s" "$p.2.il" &&
    build/qbe/qbe -o "$p.q2.s" "$p.2.il" || { echo "FAIL seed $1"; return; }
  for x in x q; do
    cc -O1 -w -no-pie -o "$p.$x" "$p.c" "$p.x1.s" "$p.${x}2.s" && timeout 20 "$p.$x" > "$p.o" || { echo "FAIL seed $1 ($x)"; head -5 "$p.o"; return; }
  done
  echo "ok seed $1"
  rm -f "$p".*
}
export -f abi
seq "$from" $((from + ${X64CG_FUZZ:-200} / 5 - 1)) | xargs -P "$jobs" -I{} bash -c 'abi "$1" > "$work/abi.$1" 2>&1' _ {}
cat "$work"/abi.* > "$work/abi"; result "random signatures" "$work/abi"

# a function that is refused is QBE's, its neighbours are ours, and they call each other
cat > "$work/part.il" <<'EOF'
export function w $second(w %n, ...) {
@start
	%big =l alloc8 5000000000
	%ap =l alloc8 32
	vastart %ap
	%a =w vaarg %ap
	ret %a
}
export function w $main() {
@start
	%r =w call $second(w 1, ..., w 42)
	%c =w cnew %r, 42
	ret %c
}
EOF
if NFCXX_X64CG=strict,stats "$cg" --qbe=build/qbe/qbe -o "$work/part.s" "$work/part.il" 2> "$work/part.err" &&
   grep -q '1 compiled, 1 refused' "$work/part.err" && cc -o "$work/part" "$work/part.s" && "$work/part"; then echo "ok a part of the module"
else echo "FAIL a part of the module"; cat "$work/part.err"; fail=1; fi

# the driver
if [ -x build/pathb/cmake/bin/cpfe ]; then
  cat > "$work/d.c" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
int main(void) {
  int a[] = {5, 3, 9, 1, 7};
  double s = 0;
  qsort(a, 5, sizeof *a, cmp);
  for (int i = 0; i < 5; i++) s = s * 10 + a[i];
  printf("%.1f\n", s / 2);
  return 0;
}
EOF
  export NFCXX_PATHB_CODEGEN=x64 NFCXX_X64CG=strict NFCXX_PATHB_FALLBACK=error
  if ./nfcc -O2 -c "$work/d.c" -o "$work/d.o" 2> "$work/d.err" && ./nfcc -O2 -g -c "$work/d.c" -o "$work/dg.o" 2>> "$work/d.err" &&
     cc -o "$work/d" "$work/d.o" && [ "$("$work/d")" = 6789.5 ] && ./nfcc -O2 -S "$work/d.c" -o "$work/d.s" &&
     grep -q '\.Lxbb' "$work/d.s"; then   # (its own labels)
    for o in d dg; do objcopy -O binary -j .text "$work/$o.o" "$work/$o.text"; done
    if cmp "$work/d.text" "$work/dg.text" && readelf -S "$work/dg.o" | grep -q '\.debug_line'; then echo "ok the driver"
    else echo "FAIL the driver with -g"; fail=1; fi
  else echo "FAIL the driver"; tail -5 "$work/d.err"; fail=1; fi
fi
exit $fail
