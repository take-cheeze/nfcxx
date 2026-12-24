#!/usr/bin/env bash
# The allocation benchmarks of tests/mrbbc/mmtk/bench/*.rb, each lowered once (as tests/mrbbc/lower/run.sh builds a
# program) and linked twice: with the runtime's own collector and with MMTk (-DMRBBC_GC_MMTK=1). Prints the best of
# MRBBC_BENCH_RUNS (default 3) wall times of each, and the collections either did. Both must print the same value.
#   tests/mrbbc/mmtk/bench.sh [NAME...]     (run under bundle exec: mrbc_rb needs the Gemfile's Prism)
# MRBBC_MMTK_LIB names the binding's archive (default: tools/mmtk-mrbbc/build.sh cargo). MMTK_* options (MMTK_PLAN,
# MMTK_THREADS, ...) reach the MMTk runs; MRBBC_GC_THRESHOLD reaches both. MRBBC_BENCH_KEEP=1 keeps the binaries
# (NAME-own, NAME-mmtk) in the work directory it prints.
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
src=$root/tools/mrbbc
rt=$root/tests/mrbbc/runtime
dir=$root/tests/mrbbc/mmtk/bench
runs=${MRBBC_BENCH_RUNS:-3}
lib=${MRBBC_MMTK_LIB:-}
if [ -z "$lib" ]; then
  lib=$("$root/tools/mmtk-mrbbc/build.sh" cargo) || { echo "FAIL: building tools/mmtk-mrbbc"; exit 1; }
fi
eval "mrbc_cmd=($(ruby "$root/bc2cpp/tools/script_world/reference_ruby.rb"))" || exit 1
MRBC=$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb
export MRBC_FALLBACK=/nonexistent
QBE=$(ruby "$root/scripts/pathb-cg.rb") || exit 1
qbe_emit_exe=$("$root/scripts/mrb.rb" --which "$root/scripts/pathb-qbe-emit.rb") || exit 1
qbe_emit() {
  if [ -n "$qbe_emit_exe" ]; then env -u MRBBC_GC_THRESHOLD -u MRBBC_GC_STATS "$qbe_emit_exe" "$@"
  else "$root/scripts/mrb.rb" "$root/scripts/pathb-qbe-emit.rb" "$@"; fi
}
work=${TMPDIR:-/tmp}/mrbbc-mmtk-bench.$$
mkdir -p "$work"
if [ -n "${MRBBC_BENCH_KEEP:-}" ]; then echo "work: $work"; else trap 'rm -rf "$work"' EXIT; fi
onig_out=$("$rt/naraku.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
c++ -std=c++17 -O1 -I"$src" -o "$work/lower" "$src/mrb_rite.cpp" "$src/mrb_lower.cpp" "$src/mrbbc_lower_main.cpp" || exit 1
for gc in own mmtk; do
  flags="-std=c99 -O2 -DMRBBC_VALUE=8"
  [ $gc = mmtk ] && flags="$flags -DMRBBC_GC_MMTK=1"
  # shellcheck disable=SC2086
  cc $flags -I"$onig_inc" -c -o "$work/mrbrt-$gc.o" "$rt/mrbrt.c" || exit 1
  # shellcheck disable=SC2086
  cc $flags -c -o "$work/driver-$gc.o" "$rt/driver.c" || exit 1
done

# best_of CMD...: the best wall time of $runs runs in seconds (3 decimals); the last run's stdout in $work/out, stderr in $work/err
best_of() {
  local best="" t0 t1 t k
  for ((k = 0; k < runs; k++)); do
    t0=$(date +%s%N)
    "$@" > "$work/out" 2> "$work/err" || { echo "FAIL"; return 1; }
    t1=$(date +%s%N)
    t=$(( (t1 - t0) / 1000000 ))
    if [ -z "$best" ] || [ "$t" -lt "$best" ]; then best=$t; fi
  done
  printf '%d.%03d' $((best / 1000)) $((best % 1000))
}

names=("$@")
[ ${#names[@]} -eq 0 ] && for f in "$dir"/*.rb; do names+=("$(basename "$f" .rb)"); done
printf '%-14s %10s %10s %8s  %s\n' program own mmtk ratio "collections (own / mmtk)"
status=0
for n in "${names[@]}"; do
  rb=$dir/$n.rb
  "${mrbc_cmd[@]}" "$MRBC" -o "$work/$n.rite" "$rb" > /dev/null 2>&1 || { echo "$n: mrbc refused it"; status=1; continue; }
  "$work/lower" --value=8 --pointer=8 --no-closed-consts --no-static-const "$work/$n.rite" > "$work/$n.ir" 2> "$work/$n.err" || { echo "$n: lowering: $(cat "$work/$n.err")"; status=1; continue; }
  qbe_emit "$work/$n.ir" > "$work/$n.ssa" 2> "$work/$n.err" && "$QBE" "$work/$n.ssa" > "$work/$n.s" 2> "$work/$n.err" ||
    { echo "$n: emit: $(cat "$work/$n.err")"; status=1; continue; }
  cc -o "$work/$n-own" "$work/$n.s" "$work/mrbrt-own.o" "$work/driver-own.o" "$onig_lib" -lm || { status=1; continue; }
  cc -o "$work/$n-mmtk" "$work/$n.s" "$work/mrbrt-mmtk.o" "$work/driver-mmtk.o" "$onig_lib" -lm "$lib" -lpthread -ldl -latomic ||
    { status=1; continue; }
  t_own=$(MRBBC_GC_STATS=1 best_of "$work/$n-own") || { echo "$n: own collector run failed"; status=1; continue; }
  v_own=$(cat "$work/out"); c_own=$(sed -n 's/.*peak [0-9]* collections \([0-9]*\).*/\1/p' "$work/err" | tail -1)
  t_mm=$(MRBBC_GC_STATS=1 best_of "$work/$n-mmtk") || { echo "$n: mmtk run failed: $(tail -2 "$work/err")"; status=1; continue; }
  v_mm=$(cat "$work/out"); c_mm=$(sed -n 's/.*peak [0-9]* collections \([0-9]*\).*/\1/p' "$work/err" | tail -1)
  if [ "$v_own" != "$v_mm" ]; then echo "FAIL $n: own printed $v_own, mmtk $v_mm"; status=1; continue; fi
  ratio=$(awk -v a="$t_own" -v b="$t_mm" 'BEGIN { printf "%.2fx", (a > 0 ? b / a : 0) }')
  printf '%-14s %9ss %9ss %8s  %s / %s\n' "$n" "$t_own" "$t_mm" "$ratio" "${c_own:-?}" "${c_mm:-?}"
done
exit $status
