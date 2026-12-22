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
kernels="dot clip mix fir matmul pipe"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/src"
printf '[project]\nname = "hls"\nversion = "0.1.0"\n[build]\nsources = ["src"]\ntarget = {type = "directory", path = "target"}\n' >"$tmp/Veryl.toml"
# Each kernel twice: with the loops pipelined, then one state after another.
for mode in "" --no-pipeline; do
  rm -rf "$tmp/src" "$tmp/target"
  mkdir "$tmp/src"
  for k in $kernels; do
    ruby "$root/scripts/pathb-dump.rb" --ir "$here/$k.cpp" >"$tmp/$k.ir"
    ruby "$root/scripts/pathb-veryl-emit.rb" --top=$k --depth=64 $mode "$tmp/$k.ir" >"$tmp/src/$k.veryl"
  done
  (cd "$tmp" && "$veryl" build --quiet)
  echo "-- ${mode:-pipelined}"
  for k in $kernels; do
    rm -rf "$tmp/obj_$k"
    verilator --cc --exe --build -Wno-fatal --top-module hls_$k --Mdir "$tmp/obj_$k" -CFLAGS "-I$here" \
      "$tmp/target/$k.sv" "$here/tb_$k.cpp" >"$tmp/$k.log" 2>&1 || { cat "$tmp/$k.log"; exit 1; }
    "$tmp/obj_$k/Vhls_$k"
  done
done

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
