#!/usr/bin/env bash
# C++ kernels to Veryl (scripts/pathb-veryl-emit.rb), simulated by Verilator and compared with the same source built by
# the host C++ compiler. Skips unless scripts/setup-pathb.sh and scripts/setup-veryl.rb have run and verilator is there.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
veryl=$root/build/veryl/bin/veryl
for need in "$root/build/pathb/cmake/bin/cpfe" "$veryl"; do
  [ -x "$need" ] || { echo "skip: no $need"; exit 0; }
done
command -v verilator >/dev/null || { echo "skip: no verilator"; exit 0; }
kernels="dot clip mix fir matmul pipe matvec axpy pairs prefix rowsum rank brief"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/src"
printf '[project]\nname = "hls"\nversion = "0.1.0"\n[build]\nsources = ["src"]\ntarget = {type = "directory", path = "target"}\n' >"$tmp/Veryl.toml"
# Each kernel in each mode: with the loops pipelined and two, one or no registers around a multiplier, then one state after
# another. They are independent, so they run at the same time.
# The generator also gives a floor for the cycles (one access to a memory a cycle). With pipelines, these have to be within
# 16 cycles of theirs: their loop nests are one pipeline each.
modes=(--mult-registers=2 --mult-registers=1 --mult-registers=0 --no-flatten --no-pipeline)
near="dot fir matmul matvec axpy rank prefix brief"
check() {
  local mode=$1 k=$2 d=$tmp/$1/$2 ir=$2 tb=tb_$2.cpp
  local -a flags=(--depth=64)
  local number=0
  case $k in # the kernels of wide.cpp
    matvec) flags=(--depth=a=64,x=8,y=8 --lanes=a=4,x=4,y=2 --unroll=4) ;;
    axpy) flags=(--depth=64 --lanes=a=4,x=4,y=4 --unroll=4) number=1 ;;
    pairs) flags=(--depth=64 --lanes=a=4,y=4 --unroll=4) number=2 ;;
    rowsum) number=1 ;;
    rank) flags=(--depth=64 --unroll=8) number=2 ;;
    brief) number=3 ;;
  esac
  case $k in
    matvec | axpy | pairs) ir=wide tb=tb_wide.cpp ;;
    prefix | rowsum | rank | brief) ir=nest tb=tb_nest.cpp ;;
  esac
  mkdir -p "$d/src"
  cp "$tmp/Veryl.toml" "$d/"
  ruby "$root/scripts/pathb-veryl-emit.rb" --top=$k "${flags[@]}" $mode "$tmp/$ir.ir" >"$d/src/$k.veryl"
  (cd "$d" && "$veryl" build --quiet)
  verilator --cc --exe --build -Wno-fatal --top-module hls_$k --Mdir "$d/obj" -CFLAGS "-I$here -DKERNEL=$number" \
    "$d/target/$k.sv" "$here/$tb" >"$d/log" 2>&1 || { cat "$d/log"; return 1; }
  local out floor cycles
  out=$("$d/obj/Vhls_$k") || { echo "$out"; return 1; }
  floor=$(sed -n '1s/.*at least \([0-9]*\) cycles.*/\1/p' "$d/src/$k.veryl")
  cycles=$(echo "$out" | sed -n 's/.* \([0-9]*\) cycles.*/\1/p')
  echo "$out${floor:+, floor $floor}"
  case " $near " in *" $k "*) ;; *) return 0 ;; esac
  case $mode in --no-*) return 0 ;; esac
  [ -n "$floor" ] && [ "$cycles" -ge "$floor" ] && [ "$cycles" -le $((floor + 16)) ] || { echo "FAIL: $k is not near its floor"; return 1; }
}
for k in dot clip mix fir matmul pipe wide nest; do ruby "$root/scripts/pathb-dump.rb" --ir "$here/$k.cpp" >"$tmp/$k.ir"; done
pids=()
for mode in "${modes[@]}"; do
  for k in $kernels; do
    (set -e; check "$mode" "$k") >"$tmp/$k$mode.out" 2>&1 &
    pids+=($!)
  done
done
status=0
n=0
for mode in "${modes[@]}"; do
  echo "-- $mode"
  for k in $kernels; do
    wait "${pids[n]}" || { echo "FAIL: $k $mode"; status=1; }
    cat "$tmp/$k$mode.out"
    n=$((n + 1))
  done
done
[ "$status" = 0 ] || exit 1

# An array of 64 accesses against a memory of 32 must stop with o_error, and a construct outside the subset is refused.
printf 'extern "C" int quot(int a, int b) { return a / b; }\n' >"$tmp/quot.cpp"
ruby "$root/scripts/pathb-dump.rb" --ir "$tmp/quot.cpp" >"$tmp/quot.ir"
status=0
ruby "$root/scripts/pathb-veryl-emit.rb" --top=quot --depth=64 "$tmp/quot.ir" >/dev/null 2>&1 || status=$?
[ "$status" = 3 ] || { echo "FAIL: division was not refused (status $status)"; exit 1; }
echo "ok: division refused"
ruby "$root/scripts/pathb-veryl-emit.rb" --top=dot --depth=32 "$tmp/dot.ir" >"$tmp/src/dot.veryl"
find "$tmp/src" -name '*.veryl' ! -name dot.veryl -delete
rm -rf "$tmp/target"
(cd "$tmp" && "$veryl" build --quiet)
verilator --cc --exe --build -Wno-fatal --top-module hls_dot --Mdir "$tmp/obj_trap" -CFLAGS "-I$here" \
  "$tmp/target/dot.sv" "$here/tb_trap.cpp" >"$tmp/trap.log" 2>&1 || { cat "$tmp/trap.log"; exit 1; }
"$tmp/obj_trap/Vhls_dot"
