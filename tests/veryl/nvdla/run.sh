#!/usr/bin/env bash
# The NVDLA-style convolution (docs/notes/veryl-nvdla.md) with 1, 2 and 4 kernels at a time, as the host C++ compiler builds it
# and as Verilator runs the module scripts/pathb-veryl-emit.rb makes of it, against a naive convolution. Then changed
# versions of it, which have to fail. The host part needs only g++; the rest skips unless scripts/setup-pathb.sh and
# scripts/setup-veryl.rb have run and verilator is there.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
veryl=$root/build/veryl/bin/veryl
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cxx=${CXX:-g++}

host() { # name, kernels at a time, source
  "$cxx" -O1 -DNATIVE -DKERNELS=$2 -DWEIGHTS=8192 "$here/tb.cpp" "$3" -o "$tmp/$1" && "$tmp/$1" 3000
}
module() { # name, kernels at a time, source, layers
  local d=$tmp/$1.d n=$2 out=
  [ "$n" = 1 ] || out=,out=$n
  mkdir -p "$d/src"
  printf '[project]\nname = "hls"\nversion = "0.1.0"\n[build]\nsources = ["src"]\ntarget = {type = "directory", path = "target"}\n' >"$d/Veryl.toml"
  ruby "$root/scripts/pathb-dump.rb" --ir -DKERNELS=$n "$3" >"$d/conv.ir"
  ruby "$root/scripts/pathb-veryl-emit.rb" --top=conv --depth=feature=4096,weight=8192,operand=128,out=4096 \
    --lanes=feature=8,weight=$((n == 4 ? 64 : 8 * n)),operand=$((2 * n))$out --unroll=8 "$d/conv.ir" >"$d/src/conv.veryl"
  (cd "$d" && "$veryl" build --quiet)
  verilator --cc --exe --build -O3 -Wno-fatal --top-module hls_conv --Mdir "$d/obj" -CFLAGS "-O1 -DKERNELS=$n -DWEIGHTS=8192" \
    "$d/target/conv.sv" "$here/tb.cpp" >"$d/log" 2>&1 || { cat "$d/log"; return 1; }
  "$d/obj/Vhls_conv" "$4"
}

# Each changes one thing: name, what, to what.
changes=(
  'half|whole##N + round##N|whole##N + 0'
  'round|(magnitude##N + 1)|(magnitude##N + 0)'
  'sign|whole##N < 0 ? half_below|false ? half_below'
  'padding|inside ? v##L : pad|inside ? v##L : 0'
  'saturate|> 128 ? -128|> 127 ? -127'
  'wide-high|INT32_MIN : INT32_MAX;|INT32_MIN : 0;'
  'wide-low|? INT32_MIN : INT32_MAX;|? 0 : INT32_MAX;'
  'relu|relu ? 0|false ? 0'
  'stride|at_y + step_row|at_y + line'
  'group|rest < 8 ? rest|rest < 0 ? rest'
  'surface|at_atom + surface|at_atom + h * line'
  'first|before##N = first1|before##N = first'
  'depthwise|end_group && depthwise|false'
  'max|(int16_t)acc##N >= (int16_t)sum##N|false'
  'max-first|max && !first1|max'
  'first-kernel|k = first_kernel;|k = 0;'
  'first-out|to_surface = first_out|to_surface = 0'
  'weight-row|wt = weight_row|wt = 0'
  'ring|& (FEATURES / 8 - 1)|& 1023'
)
wide_changes=( # with 4 kernels at a time
  'wide-late|high2 ? late##N|false ? late##N'
  'wide-to|high ? to1 + 4|false ? to1 + 4'
  'wide-operand|high ? k1 + 4|false ? k1 + 4'
  'wide-last|done && !high|done'
  'wide-step|eight ? 1 :|false ? 1 :'
  'wide-own|own ? d##N|false ? d##N'
  'wide-narrow|own = wide && depthwise|own = wide'
  'slide-before|own ? held3##N|own ? held2##N'
  'slide-first|own ? held6##N|own ? held5##N'
  'slide-two|end_x ? 2 :|end_x ? 1 :'
  'slide-stride|skip == 0 ? slide - 1|skip == 0 ? 0'
  'slide-to|end_a && skip == 0 ? next_to|end_a ? next_to'
  'slide-line|slide == 0 ? 0 : end_x ? 2|slide == 0 ? 0 : end_y ? 2'
  'wide-row|#define ROW 64|#define ROW 32'
  'wide-rest|rest = kernels - at_once|rest = kernels - KERNELS'
)
pids=() names=()
start() { # name, command...
  local name=$1; shift
  (set -e; "$@") >"$tmp/$name.out" 2>&1 &
  pids+=($!) names+=("$name")
}
for n in 1 2 4; do start host$n host host$n $n "$here/conv.cpp"; done
change_one() { # kernels at a time, change
  local name from to source
  IFS='|' read -r name from to <<<"$2"
  source=$(<"$here/conv.cpp")
  printf '%s\n' "${source/"$from"/"$to"}" >"$tmp/$name.cpp"
  ! cmp -s "$here/conv.cpp" "$tmp/$name.cpp" || { echo "FAIL: nothing to change for $name"; exit 1; }
  start "not-$name" host "not-$name" $1 "$tmp/$name.cpp"
}
for change in "${changes[@]}"; do change_one 1 "$change"; done
for change in "${wide_changes[@]}"; do change_one 4 "$change"; done
hardware=1
for need in "$root/build/pathb/cmake/bin/cpfe" "$veryl"; do [ -x "$need" ] || { echo "skip the modules: no $need"; hardware=0; }; done
command -v verilator >/dev/null || { echo "skip the modules: no verilator"; hardware=0; }
if [ $hardware = 1 ]; then
  for n in 1 2 4; do start module$n module module$n $n "$here/conv.cpp" 2500; done
  start not-module module not-module 1 "$tmp/half.cpp" 1500
fi
status=0
for i in "${!pids[@]}"; do
  name=${names[$i]} result=0
  wait "${pids[$i]}" || result=$?
  last=$(tail -n 1 "$tmp/$name.out")
  case $name in
    not-*) # it has to fail, and by a wrong output or one too many
      if [ $result != 0 ] && [[ $last == "FAIL: "*" is "*", not "* || $last == "FAIL: wrote out["* ]]; then echo "ok: $name is found"
      else echo "FAIL: $name: $last"; status=1; fi ;;
    *) echo "$name: $last"; [ $result = 0 ] || { cat "$tmp/$name.out"; status=1; } ;;
  esac
done
exit $status
