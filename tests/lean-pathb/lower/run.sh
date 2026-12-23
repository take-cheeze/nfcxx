#!/usr/bin/env bash
# Lean LCNF -> Path B -> QBE end to end (tools/lean/lean_lower), for the lowered subset.
#
# Each lower/*.lcnf is lowered to IR, emitted to QBE IL by scripts/pathb-qbe-emit.rb,
# assembled by 3rd/qbe/qbe, linked with the runtime in tests/lean-pathb/runtime, and run:
#   lower/*.lcnf      the exit status is 0 and stdout must equal the want file (stderr, where Lean prints its panics, is not compared)
#   lower/rterr/*.lcnf  a run-time panic: exit 1 and the want line must appear on stderr.
#   lower/err/*.lcnf   refused: lean_lower must exit 3 with "refused:" on stderr and empty stdout.
#
# Exit 77 (skip) when QBE or the emitter cannot run here.
set -u
cd "$(dirname "$0")" || exit 2
root="$(cd ../../.. && pwd)"
work=${TMPDIR:-/tmp}/lean-pathb-$$
trap 'rm -rf "$work"' EXIT
mkdir -p "$work" || exit 1
# QBE: QBE=... wins, then build/qbe/qbe (scripts/setup-qbe.sh, what CI builds), then the submodule's own build.
qbe=${QBE:-}
[ -n "$qbe" ] || for c in "$root/build/qbe/qbe" "$root/3rd/qbe/qbe"; do [ -x "$c" ] && { qbe=$c; break; }; done
if ! command -v ruby >/dev/null 2>&1 || [ -z "$qbe" ] || [ ! -x "$qbe" ]; then
  echo "SKIP tests/lean-pathb: need ruby and QBE (scripts/setup-qbe.sh, or QBE=path)"
  exit 77
fi
if ! c++ -std=c++17 -Wall -Wextra -o "$work/lean_lower" "$root/tools/lean/lean_lower.cpp" "$root/tools/lean/lean_lower_main.cpp"; then
  echo "FAIL tests/lean-pathb: build lean_lower"; exit 1
fi
# GMP when the headers are there (like BIGNUM=gmp in docs/notes/astro.md), else wrap.
gmp_cflags=""; gmp_ld=""
# LEANPATHB_GMP=0 forces the wrap build (no bignums), to check that configuration.
if [ "${LEANPATHB_GMP:-1}" != 0 ] && echo '#include <gmp.h>
int main(void){return 0;}' | cc -E - -o /dev/null 2>/dev/null; then
  gmp_cflags="-DLEANRT_HAVE_GMP"; gmp_ld="-lgmp"
fi
cc -std=c99 -Wall -Wextra $gmp_cflags -c -o "$work/leanrt.o" "$root/tests/lean-pathb/runtime/leanrt.c" || exit 1
cc -std=c99 -Wall -Wextra -pthread $gmp_cflags -c -o "$work/driver.o" "$root/tests/lean-pathb/runtime/driver.c" || exit 1

ruby_bin=${RUBY:-ruby}; ruby_yjit=""
yjit_check='exit(defined?(RubyVM::YJIT) && RubyVM::YJIT.enabled? ? 0 : 1)'
if ! "$ruby_bin" --yjit -e "$yjit_check" 2>/dev/null; then
  for r in /nix/store/*-ruby-4.*/bin/ruby /nix/store/*-ruby-3.*/bin/ruby; do
    [ -x "$r" ] && "$r" --yjit -e "$yjit_check" 2>/dev/null && { ruby_bin=$r; break; }
  done
fi
"$ruby_bin" --yjit -e "$yjit_check" 2>/dev/null && ruby_yjit="--yjit"

# build LCNF NAME: the program's binary in $work/NAME, or a failure message on stdout (status 1).
build() {
  local lcnf=$1 base=$2
  "$work/lean_lower" "$lcnf" > "$work/$base.ir" 2> "$work/$base.err" || { echo "lowering refused: $(cat "$work/$base.err")"; return 1; }
  "$ruby_bin" $ruby_yjit "$root/scripts/pathb-qbe-emit.rb" --inline-copies "$work/$base.ir" > "$work/$base.ssa" 2> "$work/$base.err" \
    || { echo "emitter: $(cat "$work/$base.err")"; return 1; }
  "$qbe" "$work/$base.ssa" > "$work/$base.s" 2> "$work/$base.err" || { echo "qbe: $(cat "$work/$base.err")"; return 1; }
  # -rdynamic: the tier .so (dlopen RTLD_LOCAL) resolves leanrt_nat_*/leanrt_panic against the main binary.
  cc -rdynamic -o "$work/$base.bin" "$work/$base.s" "$work/leanrt.o" "$work/driver.o" $gmp_ld -ldl -pthread -lm || { echo "link"; return 1; }
}

fail=0
n=0
# A fixture with a .needs_gmp marker checks a bignum result: skipped in the wrap build (no GMP).
skip_wrap() { [ -z "$gmp_cflags" ] && [ -e "$1" ]; }
jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
pids=()
for lcnf in ./*.lcnf; do
  base=$(basename "$lcnf" .lcnf)
  if skip_wrap "$base.needs_gmp"; then echo "skip $base (needs GMP)"; continue; fi
  while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.02; done
  # (a failure until the job has written its result: a job that is killed must not go unnoticed)
  echo "FAIL $base: the job ended without a result" > "$work/$base.fail"
  (
    if ! msg=$(build "$lcnf" "$base"); then echo "FAIL $base: $msg" > "$work/$base.fail"; exit 0; fi
    got=$("$work/$base.bin" 2>/dev/null); gs=$?
    want=$(cat "$base.want" 2>/dev/null || echo "")
    if [ "$gs" -ne 0 ] || [ "$got" != "$want" ]; then
      echo "FAIL $base: got [$got] (status $gs), want [$want]" > "$work/$base.fail"; exit 0
    fi
    # Memory: valgrind memcheck with leak checking (a leak or an invalid access exits 9). LEANPATHB_MEMCHECK=0 skips it.
    if [ "${LEANPATHB_MEMCHECK:-1}" != 0 ] && command -v valgrind >/dev/null 2>&1; then
      if ! valgrind -q --leak-check=full --error-exitcode=9 "$work/$base.bin" >/dev/null 2>"$work/$base.vg"; then
        echo "FAIL $base: memcheck: $(grep -m1 -E 'definitely lost|Invalid|uninitialised' "$work/$base.vg")" > "$work/$base.fail"; exit 0
      fi
    fi
    rm "$work/$base.fail"; : > "$work/$base.ok"
  ) &
  pids+=($!)
done
for p in "${pids[@]}"; do wait "$p" 2>/dev/null || true; done
for f in "$work"/*.fail; do [ -e "$f" ] && { cat "$f"; fail=1; }; done
for f in "$work"/*.ok; do [ -e "$f" ] && n=$((n + 1)); done

for lcnf in err/*.lcnf; do
  base=$(basename "$lcnf" .lcnf)
  "$work/lean_lower" "$lcnf" > "$work/err_$base.ir" 2> "$work/err_$base.err"
  status=$?
  if [ "$status" -ne 3 ] || [ -s "$work/err_$base.ir" ] || ! grep -q '^refused: ' "$work/err_$base.err"; then
    echo "FAIL err/$base: expected a refusal (exit 3), got exit $status: $(cat "$work/err_$base.err")"
    fail=1; continue
  fi
  n=$((n + 1))
done

rpids=()
for lcnf in rterr/*.lcnf; do
  base=$(basename "$lcnf" .lcnf)
  while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.02; done
  # (a failure until the job has written its result: a job that is killed must not go unnoticed)
  echo "FAIL rterr/$base: the job ended without a result" > "$work/rterr_$base.fail"
  (
    if ! msg=$(build "$lcnf" "rterr_$base"); then echo "FAIL rterr/$base: $msg" > "$work/rterr_$base.fail"; exit 0; fi
    got=$("$work/rterr_$base.bin" 2>&1); gs=$?
    want=$(cat "rterr/$base.want" 2>/dev/null || echo "")
    if [ "$gs" -ne 1 ] || [ -z "$want" ] || [ "${got#*"$want"}" = "$got" ]; then
      echo "FAIL rterr/$base: expected exit 1 with '$want', got exit $gs: '$got'" > "$work/rterr_$base.fail"; exit 0
    fi
    rm "$work/rterr_$base.fail"; : > "$work/rterr_$base.ok"
  ) &
  rpids+=($!)
done
for p in "${rpids[@]}"; do wait "$p" 2>/dev/null || true; done
for f in "$work"/rterr_*.fail; do [ -e "$f" ] && { cat "$f"; fail=1; }; done
for f in "$work"/rterr_*.ok; do [ -e "$f" ] && n=$((n + 1)); done

# tier: with a threshold of 1 the C-tier compiles on first call, serves from the
# hash cache on the second run, and prints the same result as the generic path.
# LEANTIER_STATS=1 asserts compiled=1 then cache_hits=1, no aborts.
if [ -n "$(ls tier/*.lcnf 2>/dev/null)" ]; then
  for lcnf in tier/*.lcnf; do
    base=$(basename "$lcnf" .lcnf)
    if skip_wrap "tier/$base.needs_gmp"; then echo "skip tier/$base (needs GMP)"; continue; fi
    # The tier section tests tier takeover of a called function: the small-function inliner would remove that call.
    if ! msg=$(LEAN_PATHB_NOINLINE_SMALL=1 build "$lcnf" "tier_$base"); then echo "FAIL tier/$base: $msg"; fail=1; continue; fi
    want=$(cat "tier/$base.want" 2>/dev/null || echo "")
    rm -rf "${TMPDIR:-/tmp}/lean-tier-$(id -u)"
    got=$(LEANTIER_THRESHOLD=1 LEANTIER_STATS=1 "$work/tier_$base.bin" 2> "$work/tier_$base.stats"); gs=$?
    stats=$(cat "$work/tier_$base.stats")
    if [ "$gs" -ne 0 ] || [ "$got" != "$want" ]; then
      echo "FAIL tier/$base: got [$got] (status $gs), want [$want]"; fail=1; continue
    fi
    case "$stats" in
      *"compiled=1"*aborts=0*) ;;
      *) echo "FAIL tier/$base: expected a fresh compile without aborts, got [$stats]"; fail=1; continue ;;
    esac
    got2=$(LEANTIER_THRESHOLD=1 LEANTIER_STATS=1 "$work/tier_$base.bin" 2> "$work/tier_$base.stats2"); gs2=$?
    stats2=$(cat "$work/tier_$base.stats2")
    if [ "$gs2" -ne 0 ] || [ "$got2" != "$want" ]; then
      echo "FAIL tier/$base (rerun): got [$got2] (status $gs2), want [$want]"; fail=1; continue
    fi
    case "$stats2" in
      *"cache_hits=1"*aborts=0*) ;;
      *) echo "FAIL tier/$base (rerun): expected a cache hit without aborts, got [$stats2]"; fail=1; continue ;;
    esac
    # LEANTIER=0 must give the same result through the generic path.
    got3=$(LEANTIER=0 "$work/tier_$base.bin" 2>/dev/null); gs3=$?
    if [ "$gs3" -ne 0 ] || [ "$got3" != "$want" ]; then
      echo "FAIL tier/$base (notier): got [$got3] (status $gs3), want [$want]"; fail=1; continue
    fi
    n=$((n + 1))
  done
fi

if [ "$fail" -ne 0 ]; then
  echo "lean-pathb: FAILED"
  exit 1
fi
echo "lean-pathb: $n programs match (or are refused as required)"
