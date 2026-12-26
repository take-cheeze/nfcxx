#!/usr/bin/env bash
# A first build in parts (docs/notes/mrustc-speed.md, "The first build"): the translator lowers the functions in
# several processes and writes the module as parts for as many SSA steps. For every fixture the IR is the one the
# single process writes, byte for byte, and the program built from the parts prints what the program built whole
# does. MONOMIR_PARTS_MIN=0 takes the size limits off, so the small fixtures go in parts too.
# Needs scripts/setup-mrustc.sh, the snapshot compiler and the compiled pathb-ssa-build.
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
mrustc=$root/build/mrustc/src/bin/mrustc-snapshot
[ -x "$mrustc" ] || mrustc=$root/build/mrustc/src/bin/mrustc
std=${MRUSTC_STD:-$root/build/mrustc/src/output-1.90.0}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
unset NFCXX_CACHE NFCXX_CACHE_LOG MRUSTC_NFCC_KEEP MRUSTC_MONOMIR_OWN NFCXX_SSA_JOBS
pass=0; fail=0; split=0; native=0; gaps=0
compiled=$root/build/mrbbc-scripts/monomir-to-pathb
. "$root/scripts/nfcxx-mrbbc-fresh.sh"
nfcxx_mrbbc_fresh "$root" "$compiled" || compiled=""
for src in "$root"/tests/mrustc/*.rs; do
  name=$(basename "$src" .rs)
  case $name in speed|time|dlopen|shared_load) continue ;; esac   # (their output is the time, or an address)
  [ $# -eq 0 ] || [[ " $* " == *" $name "* ]] || continue
  if ! MRUSTC_TARGET_VER=1.90 "$mrustc" "$src" -o "$tmp/prog" -L "$std" --edition 2021 -C codegen-type=monomir >/dev/null 2>&1; then
    echo "skip $name: it does not compile"; continue
  fi
  ok=1
  MRUSTC_MONOMIR_BSF=1 ruby --disable-gems "$root/scripts/monomir-to-pathb.rb" prog.mir whole.ir >/dev/null 2>&1 || ok=0
  rm -f parts.ir.part*
  MONOMIR_PARTS=4 MONOMIR_PARTS_MIN=0 MRUSTC_MONOMIR_BSF=1 ruby --disable-gems -r"$root/scripts/monomir-parallel.rb" "$root/scripts/monomir-to-pathb.rb" prog.mir parts.ir >/dev/null 2>&1 || ok=0
  if [ $ok = 0 ] || ! cmp -s whole.ir parts.ir; then
    echo "FAIL $name: the IR of the processes differs from the single one's"; fail=$((fail + 1)); continue
  fi
  [ ! -f parts.ir.part0 ] || split=$((split + 1))
  # the translator built with mrbbc (scripts/setup-mrbbc-scripts.rb --script=monomir-to-pathb), when it is there and
  # fresh: the same IR and the same parts, or a refusal (NotImplementedError) where the runtime lacks a form
  if [ -n "$compiled" ]; then
    rm -f comp.ir comp.ir.part*
    if MONOMIR_PARTS=4 MONOMIR_PARTS_MIN=0 MRUSTC_MONOMIR_BSF=1 "$compiled" prog.mir comp.ir >/dev/null 2>comp.err; then
      if ! cmp -s whole.ir comp.ir || { [ -f parts.ir.part0 ] && ! cmp -s parts.ir.part0 comp.ir.part0; }; then
        echo "FAIL $name: the IR of the translator built with mrbbc differs"; fail=$((fail + 1)); continue
      fi
      native=$((native + 1))
    elif grep -q 'NotImplementedError' comp.err; then
      gaps=$((gaps + 1))   # (a form the runtime does not have yet: it says so and writes nothing)
    else
      echo "FAIL $name: the translator built with mrbbc: $(tail -1 comp.err)"; fail=$((fail + 1)); continue
    fi
  fi
  if ! NFCXX_SSA_JOBS=1 "$root/scripts/mrustc-monomir.sh" "$src" -o whole >log 2>&1 ||
     ! MONOMIR_PARTS_MIN=0 "$root/scripts/mrustc-monomir.sh" "$src" -o parts >>log 2>&1; then
    echo "FAIL $name: build: $(tail -2 log | tr '\n' ' ')"; fail=$((fail + 1)); continue
  fi
  want=$(./whole 2>&1 </dev/null); want_rc=$?
  got=$(./parts 2>&1 </dev/null); rc=$?
  if [ "$rc" != "$want_rc" ] || [ "$got" != "$want" ]; then
    echo "FAIL $name: the program in parts prints '$(printf %s "$got" | head -c 160)', exit $rc"; fail=$((fail + 1)); continue
  fi
  pass=$((pass + 1))
done
# without the limits taken off: a part for each 43 KB of IR, so a small module is one and the larger ones are as many as they need
for name in hello speed threads; do
  [ $# -eq 0 ] || [[ " $* " == *" $name "* ]] || continue
  src=$root/tests/mrustc/$name.rs
  [ -f "$src" ] || continue
  rm -f size.ir size.ir.part*
  if ! MRUSTC_TARGET_VER=1.90 "$mrustc" "$src" -o "$tmp/prog" -L "$std" --edition 2021 -C codegen-type=monomir -O >/dev/null 2>&1 ||
     ! MONOMIR_PARTS=4 MRUSTC_MONOMIR_BSF=1 ruby --disable-gems -r"$root/scripts/monomir-parallel.rb" "$root/scripts/monomir-to-pathb.rb" prog.mir size.ir >/dev/null 2>&1; then
    echo "FAIL $name: no IR for the count of its parts"; fail=$((fail + 1)); continue
  fi
  want=$(( $(wc -c <size.ir) / 43000 ))
  [ $want -le 4 ] || want=4
  [ $want -ge 2 ] || want=0
  got=$(find . -maxdepth 1 -name 'size.ir.part*' | wc -l)
  if [ "$got" != "$want" ]; then
    echo "FAIL $name: $got parts for $(wc -c <size.ir) bytes of IR, not $want"; fail=$((fail + 1))
  fi
done
echo "parts: pass $pass fail $fail, $split modules written as parts, $native the same from the translator built with mrbbc ($gaps it refuses)"
[ $fail -eq 0 ] && [ $split -gt 0 ]
