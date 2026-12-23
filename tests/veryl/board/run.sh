#!/usr/bin/env bash
# The kernels of tests/veryl/hls and two ONNX models in the top level of scripts/veryl-board.rb, compared with the host.
#   tests/veryl/board/run.sh                       in Verilator, down to the UART pins
#   TTY=/dev/ttyUSB1 tests/veryl/board/run.sh      on a Tang Nano 20K: builds the bitstreams and loads each into SRAM
#                                                  with $LOADER (default openFPGALoader); the flash is not written
# KERNELS="dot mlp4" runs only those. The ONNX models do not reach 81 MHz; 72 is enough.
# MNIST=DIR with the data set adds a digit classifier, trained first (tests/veryl/onnx/mnist_model.py); TRIALS=10000 has
# it read the whole test set.
# MHZ=N clocks it from the PLL instead of the 27 MHz oscillator (a whole number, for the simulation's sake).
# Skips what it has no tools for: scripts/setup-pathb.sh and setup-veryl.rb must have run; the ONNX layer needs $PYTHON
# (default python3) with onnx, onnxruntime and numpy. TRIALS= sets the trials of a kernel (10 simulated, 200 on the board).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
python=${PYTHON:-python3}
loader=${LOADER:-openFPGALoader}
tty=${TTY:-}
mhz=${MHZ:-27}
trials=${TRIALS:-$([ -n "$tty" ] && echo 200 || echo 10)}
for need in "$root/build/pathb/cmake/bin/cpfe" "$root/build/veryl/bin/veryl"; do
  [ -x "$need" ] || { echo "skip: no $need"; exit 0; }
done
tool=$([ -n "$tty" ] && echo "$loader" || echo verilator)
command -v "$tool" >/dev/null || { echo "skip: no $tool"; exit 0; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
names=(dot clip mix fir matmul pipe trap)
if "$python" -c 'import numpy, onnx, onnxruntime' 2>/dev/null; then names+=(onnx onnx8 mlp mlp4); else echo "skip: onnx ($python lacks a package)"; fi
if [ -n "${MNIST:-}" ]; then names+=(digits digits4 digits8); fi
if [ -n "${KERNELS:-}" ]; then read -ra names <<<"$KERNELS"; fi

# Everything up to the program that talks to the board: $tmp/NAME/test, and the bitstream or the simulation in it.
build() {
  local k=$1 d=$tmp/$1 source=$here/kernels.cpp
  local -a all=(dot clip mix fir matmul pipe trap)
  local number=0 # in kernels.cpp
  while [ $number -lt ${#all[@]} ] && [ "${all[number]}" != "$k" ]; do number=$((number + 1)); done
  local -a flags=(-O2 -std=c++20 "-I$here" "-I$d" "-DKERNEL=$number")
  mkdir -p "$d"
  if [[ $k == onnx* || $k == mlp* || $k == digits* ]]; then # NAME8: 8 products a cycle
    local lanes=${k//[a-z]/}
    local model="1 64 0.02 0 16,0.01,0,0.5,0,relu"
    # the sizes of a digit classifier, random weights
    if [[ $k == mlp* ]]; then model="1 784 0.02 0 32,0.01,0,1.5,0,relu 10,0.01,0,0.5,0,none"; fi
    # shellcheck disable=SC2086
    source=$here/onnx.cpp
    if [[ $k == digits* ]]; then
      "$python" "$root/tests/veryl/onnx/mnist_model.py" "$MNIST" "$d"
    else
      "$python" "$root/tests/veryl/onnx/make_model.py" "$d" 100 $model
    fi
    ruby "$root/scripts/onnx-veryl.rb" "--lanes=${lanes:-1}" "$d/model.onnx" "$d"
    mv "$d/model.veryl" "$d/kernel.veryl"
  else
    local top=$k depth=64
    if [ "$k" = trap ]; then top=dot depth=32; fi
    ruby "$root/scripts/pathb-dump.rb" --ir "$root/tests/veryl/hls/$top.cpp" >"$d/kernel.ir"
    ruby "$root/scripts/pathb-veryl-emit.rb" --top=$top --depth=$depth "$d/kernel.ir" >"$d/kernel.veryl"
  fi
  ruby "$root/scripts/veryl-board.rb" "--mhz=$mhz" "$d/kernel.veryl" "$d/board"
  if [ -n "$tty" ]; then
    ruby "$root/scripts/veryl-build.rb" "--mhz=$mhz" "$d/board" board_Top
    g++ "${flags[@]}" "$source" -o "$d/test"
  else
    (cd "$d/board" && "$root/build/veryl/bin/veryl" build --quiet)
    verilator --cc --exe --build -Wno-fatal --top-module board_Top --Mdir "$d/obj" -CFLAGS "${flags[*]} -DSIM=$mhz" \
      "$d"/board/target/*.sv "$here/pll.sv" "$source"
    ln -s obj/Vboard_Top "$d/test"
  fi
}
run() {
  local d=$tmp/$1
  if [ -n "$tty" ]; then exec 9>"${TMPDIR:-/tmp}/veryl-board.lock"; flock 9; fi # one kernel at a time on the board
  if [ -n "$tty" ]; then
    "$loader" -b tangnano20k "$d/board/board_Top.fs" >"$d/load.log" 2>&1 || { cat "$d/load.log"; echo "FAIL: loading $1"; return 1; }
  fi
  if [[ $1 == onnx* || $1 == mlp* || $1 == digits* ]]; then "$d/test" "$d" "$trials" $tty; else "$d/test" "$trials" $tty; fi
}

pids=()
for i in "${!names[@]}"; do
  (set -e; build "${names[i]}") >"$tmp/${names[i]}.log" 2>&1 &
  pids+=($!)
done
status=0
for i in "${!names[@]}"; do
  if ! wait "${pids[i]}"; then
    echo "FAIL: building ${names[i]}"
    tail -20 "$tmp/${names[i]}.log"
    status=1
  elif ! (run "${names[i]}"); then
    status=1
  fi
done
exit $status
