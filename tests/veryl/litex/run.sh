#!/usr/bin/env bash
# Kernels of tests/veryl/hls as peripherals of a LiteX SoC (scripts/veryl_litex.py).
#   tests/veryl/litex/run.sh                      over the SoC's bus in Verilator, without a CPU
#   CPU=1 tests/veryl/litex/run.sh                firmware.cpp in Verilator on the board's SoC with a model of its SDRAM (half a
#                                                 minute), once with matmul's copies over the bus and once over the SDRAM's port
#   TTY=/dev/ttyUSB1 tests/veryl/litex/run.sh     on a Tang Nano 20K: builds LiteX's SoC for it (VexRiscv, SDRAM), loads it into
#                                                 SRAM with $LOADER and runs firmware.cpp on its CPU. The flash is not written
# NFCXX=1 with CPU=1 or TTY=: the firmware's C and C++ compiled by nfcc and nfcxx --target=rv32 (rv32i for the minimal CPU,
# docs/notes/pathb-cg.md) instead of gcc. LiteX's own libraries and BIOS stay gcc's.
# The SoC takes about 8 minutes to place and route; SOC=DIR keeps it there and uses it if it is already built. SEED=N is
# nextpnr's. CLOCK=N is the SoC's clock on the board in MHz, 48, with CONV 63 or with CONV=4 60. COPIES=dma is for copies over the bus there;
# sdram, a port to the SDRAM, is the default. PADS=1 puts the SDRAM's registers into the pads
# and needs a GOWIN_PACK that can do that (docs/notes/veryl-fpga.md). CPU_VARIANT is LiteX's for the VexRiscv, standard or with CONV=4 lite and on the board minimal.
# CHECKS=1 with TTY=: features.cpp instead, without kernels: std::atomic, long double and float arithmetic on the board's CPU.
# CPU_TYPE is LiteX's CPU for the board then, vexriscv; CPU_TYPE=femtorv CPU_VARIANT=petitbateau has an FPU for float (NFCXX=1
# compiles for rv32f then; LiteX downloads the CPU's Verilog into the working directory, where this leaves it).
# HARTS=2 with CHECKS=1 and CPU_VARIANT=minimal: a second such CPU and a lock in the SoC, and harts.cpp on both.
# MNIST=DIR with the data set, with CPU=1 or TTY=: the digit classifier of tests/veryl/onnx/mnist_model.py instead of those
# kernels, with 8 products a cycle (LANES=4: 4), on the first IMAGES (1000 simulated, 100 on the board) of the test set. Needs
# an $ONNX_PYTHON (default $PYTHON) with onnx, onnxruntime and numpy.
# CONV=1, 2 or 4 with CPU=1 or TTY=: the convolution of tests/veryl/nvdla with that many kernels at a time instead, on LAYERS (60)
# layers. The simulation runs PARTS (6) shares of them at the same time.
# CNN=DIR with the data set, too: the network of tests/veryl/nvdla/cnn_model.py on that module (CONV=4 if not given), on the first IMAGES
# (100 simulated, 1000 on the board) of the test set, PASSES (1) times. Needs $ONNX_PYTHON as well. MODEL=DIR keeps the trained one there.
# ONNX=FILE, with CNN: that model instead, quantized, of float32 pixels from 0 to 255 (scripts/onnx-nvdla.rb).
# TIMES=1, with CNN: each layer waits for the end of the one before, for a time of each.
# PAIRS=0, with CNN: each layer on its own, none in turns with the next.
# RELAYS=0, with CONV or CNN: no groups of kernels that relieve one another (Relay in ../nvdla/driver.h).
# If CNN has inputs.bin, labels.bin and reference.bin, those are taken, for any network (../nvdla/resnet8.py).
# A run on the board that fails keeps what the board sent, in a file under $TMPDIR whose name it prints.
# Skips unless scripts/setup-pathb.sh and setup-veryl.rb have run and $PYTHON (default python3) has litex (with CPU or on the board
# also litex-boards, litedram, the VexRiscv, picolibc and compiler-rt packages, meson, ninja and a riscv64-unknown-elf-gcc in PATH).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
python=${PYTHON:-python3}
loader=${LOADER:-openFPGALoader}
tty=${TTY:-}
for need in "$root/build/pathb/cmake/bin/cpfe" "$root/build/veryl/bin/veryl"; do
  [ -x "$need" ] || { echo "skip: no $need"; exit 0; }
done
"$python" -c 'import litex' 2>/dev/null || { echo "skip: $python has no litex"; exit 0; }
tool=$([ -n "$tty" ] && echo "$loader" || echo verilator)
command -v "$tool" >/dev/null || { echo "skip: no $tool"; exit 0; }
[ -z "$tty${CPU:-}" ] || command -v riscv64-unknown-elf-gcc >/dev/null || { echo "skip: no riscv64-unknown-elf-gcc"; exit 0; }
tmp=$(mktemp -d)
# What the board sent is all there is to tell why a run on it failed, and it may not happen again: that is kept.
end() {
  local status=$?
  if [ $status != 0 ] && [ -s "$tmp/raw" ]; then
    local kept
    kept=$(mktemp "${TMPDIR:-/tmp}/veryl-board-XXXXXX.log") && cp "$tmp/raw" "$kept" && echo "what the board sent: $kept"
  fi
  rm -rf "$tmp"
}
trap end EXIT
kernels=() parts=1 run_firmware="#include \"$here/firmware.cpp\""
if [ -n "${MNIST:-}" ]; then
  mkdir "$tmp/model"
  "${ONNX_PYTHON:-$python}" "$root/tests/veryl/onnx/mnist_model.py" "$MNIST" "$tmp/model"
  ruby "$root/scripts/onnx-veryl.rb" "--lanes=${LANES:-8}" "$tmp/model/model.onnx" "$tmp/model"
  kernels=("@$tmp/model/model.veryl")
  export SRAM=0x1000 # 2 of the 46 block RAMs less; the classifier needs them
  run_firmware="#define DIR \"$tmp/model\"
#define MODEL \"$tmp/model/model.cpp\"
#define DIMS \"$tmp/model/dims.h\"
#define IMAGES ${IMAGES:-$([ -n "$tty" ] && echo 100 || echo 1000)}
#include \"$here/digits.cpp\""
fi
if [ -n "${CNN:-}" ]; then CONV=${CONV:-4}; fi
if [ -n "${CONV:-}" ]; then
  # What 1024 rows of the memories hold. With 4 it is twice that of input, which lets most layers load a strip while the one before is
  # computed (docs/notes/veryl-nvdla.md), and the chip's 46 block RAMs are all in use, with less for the SoC.
  features=8192 outs=8192
  if [ "$CONV" = 4 ]; then
    features=16384
    export SRAM=0x1000
    # A block of the chip's 24 for multipliers has 2 MULT18X18 or 4 MULT9X9, and nextpnr does not move the former once they have a place. The
    # module has 64 of the latter, which need 16 blocks, and 8 of the former; with the 4 of the standard CPU they were in too many blocks for 6 of
    # 8 seeds. The lite one has none. It has no data cache either, and its own longest path and the SDRAM controller's are 15
    # to 18 ns, by the placement: of 3 seeds asked for 60 MHz none reached them by the analyser of gowin-rs-flow (56.9 to 57.8),
    # though the two that were tried passed on the board. With the larger memories 4 of 4 did (60.9 to 62.7), and 2 of 2 asked for 54
    # had 65.9 and 61.6. As it is now, seeds 1 to 4 have 60.0, 61.6, 58.6 and 61.7, and asked for 57 the first two have 59.8 and 55.0: so 60.
    # With layers in turns seed 2 has no legal placement, 1, 3 and 4 have 62.6, 61.9 and 60.0, but 1 sends nothing on the board: so seed 3.
    # With loads of 4 bits seeds 1 to 5 have 61.3, 61.2, 57.2, 60.2 and 60.9; 1, 4 and 5 were run and pass: so seed 1. A
    # changed SoC wants its seeds looked at again, and run (docs/notes/veryl-nvdla.md).
    # With two lines of a depthwise output at a time there is no room for the lite CPU on the board: the minimal one. In simulation the lite one stays, as
    # the tests have it compute too. Of seeds 1 to 6, 1, 4 and 5 have 64.6, 58.3 and 61.7 MHz by the analyser, and 2, 3 and 6 found no legal placement: so seed 1 again.
    export CPU_VARIANT=${CPU_VARIANT:-$([ -n "$tty" ] && echo minimal || echo lite)} CLOCK=${CLOCK:-60} SEED=${SEED:-1}
  fi
  export CLOCK=${CLOCK:-63} CONV
  sizes=(FEATURES=$features WEIGHTS=$((8192 * CONV)) OPERANDS=128 OUTS=$outs KERNELS=$CONV LAYERS=${LAYERS:-60} RELAYS=${RELAYS:-1})
  lanes=feature=8,weight=$((CONV == 4 ? 64 : 8 * CONV)),operand=$((2 * CONV))
  if [ "$CONV" != 1 ]; then lanes+=,out=$CONV; fi
  ruby "$root/scripts/pathb-dump.rb" --ir "-DKERNELS=$CONV" "-DFEATURES=$features" "$here/../nvdla/conv.cpp" >"$tmp/conv.ir"
  ruby "$root/scripts/pathb-veryl-emit.rb" --top=conv --depth="feature=$features,weight=$((8192 * CONV)),operand=128,out=$outs" \
    --lanes="$lanes" --unroll=8 "$tmp/conv.ir" >"$tmp/conv.veryl"
  "${CXX:-g++}" -std=c++20 -O2 -DEXPECTED "${sizes[@]/#/-D}" -x c++ "$here/../nvdla/layers.h" -o "$tmp/answers"
  "$tmp/answers" >"$tmp/answers.bin"
  kernels=("@$tmp/conv.veryl")
  if [ -z "$tty" ]; then parts=${PARTS:-6}; fi # most of the simulated time is the CPU's, to make the data
  run_firmware="${tty:+#define STRESS}
#define FIRST 0
#define ANSWERS \"$tmp/answers.bin\"
$(for size in "${sizes[@]}"; do echo "#define ${size/=/ }"; done)
#include \"$here/layers.cpp\""
  if [ -n "${CNN:-}" ]; then
    parts=1
    model=$(realpath -m "${MODEL:-$tmp/model}")
    mkdir -p "$model"
    if [ -n "${ONNX:-}" ]; then
      onnx=$(realpath "$ONNX")
      if [ -f "$CNN/reference.bin" ]; then ln -s "$(realpath "$CNN")"/{inputs,labels,reference}.bin "$tmp"
      else "${ONNX_PYTHON:-$python}" "$here/../nvdla/onnx_models.py" digits "$onnx" "$CNN" "$tmp"; fi
    else
      onnx=$model/model.onnx
      [ -f "$model/labels.bin" ] || "${ONNX_PYTHON:-$python}" "$here/../nvdla/cnn_model.py" "$CNN" "$model"
      ln -s "$model"/{inputs,labels}.bin "$tmp"
      ln -s "$model/expected.bin" "$tmp/reference.bin"
    fi
    ruby "$root/scripts/onnx-nvdla.rb" "--kernels=$CONV" "$onnx" "$tmp"
    # What the module has to answer: the same integers on the host. cnn_model.py computed them too; onnxruntime's may be off by OFF
    # (2; the differences grow with the number of layers).
    "${CXX:-g++}" -std=c++20 -O2 -w -DEXPECTED "${sizes[@]/#/-D}" -DOFF=$([ -n "${ONNX:-}" ] && echo "${OFF:-2}" || echo 0) "-DNET=\"$tmp/net.h\"" \
      "$here/../nvdla/net.cpp" -o "$tmp/net"
    "$tmp/net" "$tmp" "$tmp/inputs.bin" "$tmp/reference.bin" "$tmp/expected.bin"
    # The runs, made here: the SoC's CPU would take long. The registers have their numbers in CONV_REGISTERS for addresses.
    { echo '#include <stdint.h>'
      count=0
      for name in start $(grep -o 'X([a-z_]*, [A-Z_]*)' "$here/../nvdla/driver.h" | sed 's/X(\(.*\), .*/\1/'); do # not all are there with fewer kernels
        echo "static void conv_${name}_write(uint32_t) {}"
        echo "#define CSR_CONV_${name^^}_ADDR $((count++))"
      done
      for name in ready status cycles; do echo "static uint32_t conv_${name}_read() { return 1; }"; done
      echo '#define CSR_CONV_DMA_OUT_STRIDE_SIZE 1'
      echo '#define CSR_CONV_STATUS_ADDR 0'
    } >"$tmp/registers.h"
    # -fpermissive: the SDRAM's addresses have 32 bits
    "${CXX:-g++}" -std=c++20 -O2 -w -fpermissive "${sizes[@]/#/-D}" -DTIMES="${TIMES:-0}" -DPAIRS="${PAIRS:-1}" "-DNET=\"$tmp/net.h\"" "-DREGISTERS=\"$tmp/registers.h\"" \
      "$here/runs.cpp" -o "$tmp/runs"
    "$tmp/runs" "$tmp"
    run_firmware="$(for size in "${sizes[@]}"; do echo "#define ${size/=/ }"; done)
#define DIR \"$tmp\"
#define NET \"$tmp/net.h\"
#define RUNS_H \"$tmp/runs.h\"
#define IMAGES ${IMAGES:-$([ -n "$tty" ] && echo 1000 || echo 100)}
#define PASSES ${PASSES:-1}
#define TIMES ${TIMES:-0}
#define CPU_PRODUCTS $([ -n "$tty" ] && [ "${CPU_VARIANT:-}" != minimal ] && echo 20000000 || echo 1000000)
#include \"$here/cnn.cpp\""
  fi
fi
if [ -n "${CHECKS:-}" ]; then
  run_firmware="#include \"$here/$([ "${HARTS:-1}" = 2 ] && echo harts || echo features).cpp\""
fi
for k in matmul:64 pipe:64 dot:32; do # 32 elements are too few for dot
  if [ -n "${MNIST:-}${CONV:-}${CHECKS:-}" ]; then break; fi
  name=${k%:*}
  ruby "$root/scripts/pathb-dump.rb" --ir "$here/../hls/$name.cpp" >"$tmp/$name.ir"
  ruby "$root/scripts/pathb-veryl-emit.rb" --top="$name" --depth="${k#*:}" "$tmp/$name.ir" >"$tmp/$name.veryl"
  dma=
  if [ "$name" = matmul ]; then dma=@; fi # it copies by itself as well
  kernels+=("$dma$tmp/$name.veryl")
done

fwmake=()
if [ -n "${NFCXX:-}" ]; then
  target=$([ "${CPU_VARIANT:-}" = minimal ] && echo rv32i || echo rv32)
  if [ "${CPU_VARIANT:-}" = petitbateau ]; then
    target=rv32f
    export NFCXX_RV32_MARCH=rv32imfc # no atomic instructions there
  fi
  export RV32_PREFIX=${RV32_PREFIX:-riscv64-unknown-elf-}
  fwmake=("CC=$root/nfcc --target=$target -std=gnu99" "CX=$root/nfcxx --target=$target")
fi

# firmware SOC DIR: DIR/demo/demo.bin for the SoC built in SOC
firmware() {
  (
    cd "$2"
    "$python" -m litex.soc.software.demo.demo --build-path "$1" --with-cxx # for its Makefile and linker script
    cp "$here/main.c" demo/main.c
    printf '#define RUN "%s"\n%s\n' "${run:-}" "$run_firmware" >demo/hellocpp.cpp
    make -C demo BUILD_DIR="$1" WITH_CXX=1 ${fwmake[@]+"${fwmake[@]}"}
  ) >"$2/log" 2>&1 || { tail -20 "$2/log"; return 1; }
}

# simulate HOW: the firmware in Verilator, matmul copying by HOW
simulate() {
  local dir=$tmp/$1 cpu
  mkdir "$dir"
  "$python" -W ignore "$here/soc.py" cpu "$dir/soc" "${kernels[@]/#@/$1:}" >"$dir/log" 2>&1 || { tail -20 "$dir/log"; return 1; }
  local part pids=() status=0 whole=$run_firmware
  for ((part = 0; part < parts; part++)); do
    mkdir "$dir/$part"
    if [ $parts != 1 ]; then # an equal share of the layers
      local all=${LAYERS:-60}
      run_firmware=$(sed "s/^#define FIRST .*/#define FIRST $((all * part / parts))/; s/^#define LAYERS .*/#define LAYERS $((all * (part + 1) / parts))/" <<<"$whole")
    fi
    firmware "$dir/soc" "$dir/$part" || return 1
    cp "$dir"/soc/gateware/*.init "$dir/$part"
    # The firmware is in the SDRAM from the start: 256 words of each of the 4 banks in turn.
    ruby -e 'words = File.binread(ARGV[0]).unpack("V*").each_slice(256).to_a
    4.times { |b| File.write("#{ARGV[1]}/soc_mem#{"_#{b}" if b > 0}.init", words.each_slice(4).flat_map { |r| (r[b] || []) + [0] * (256 - (r[b] || []).size) }.map { |w| "%08x\n" % w }.join) }' \
    "$dir/$part/demo/demo.bin" "$dir/$part"
  done
  cpu=$("$python" -c 'import sys, pythondata_cpu_vexriscv as v; from litex.soc.cores.cpu.vexriscv.core import CPU_VARIANTS as c
print(f"{v.data_location}/{c[sys.argv[1]]}.v")' "${CPU_VARIANT:-standard}")
  verilator --cc --exe --build -j 8 -O3 -Wno-fatal --top-module soc --Mdir "$dir/obj" -CFLAGS "-O2 -std=c++20" \
    "$dir/soc/gateware/soc.v" "$cpu" "$dir"/soc/kernels/*/target/*.sv "$here/cpu.cpp" >"$dir/log" 2>&1 || { tail -20 "$dir/log"; return 1; }
  for ((part = 0; part < parts; part++)); do (cd "$dir/$part" && "$dir/obj/Vsoc") >"$dir/$part/out" & pids+=($!); done
  for ((part = 0; part < parts; part++)); do
    wait "${pids[$part]}" || true
    grep -aE '^(ok|FAIL|matmul|digits|layer|cnn|TEST)' "$dir/$part/out" | sed "s/^/$1: /"
    grep -aq '^TEST PASSED' "$dir/$part/out" || status=1
  done
  return $status
}

if [ -z "$tty" ] && [ -n "${CPU:-}" ]; then
  PATH=$(dirname "$(command -v "$python")"):$PATH # meson and ninja
  if [ -n "${MNIST:-}${CNN:-}" ]; then simulate sdram; exit; fi
  simulate dma >"$tmp/bus" & bus=$!
  simulate sdram || { cat "$tmp/bus"; exit 1; }
  wait $bus || { cat "$tmp/bus"; exit 1; }
  cat "$tmp/bus"
  exit
fi

if [ -z "$tty" ]; then
  # one kernel with lanes as well
  ruby "$root/scripts/pathb-dump.rb" --ir "$here/../hls/wide.cpp" >"$tmp/wide.ir"
  ruby "$root/scripts/pathb-veryl-emit.rb" --top=matvec --depth=a=64,x=8,y=8 --lanes=a=4,x=4,y=2 --unroll=4 "$tmp/wide.ir" >"$tmp/matvec.veryl"
  ruby "$root/scripts/pathb-dump.rb" --ir "$here/chain.cpp" >"$tmp/chain.ir"
  ruby "$root/scripts/pathb-veryl-emit.rb" --top=chain --depth=in=64,out=64 "$tmp/chain.ir" >"$tmp/chain.veryl"
  (cd "$tmp" && "$python" -W ignore "$here/soc.py" sim "$tmp/soc" "${kernels[@]/#@/dma:}" "dma:$tmp/matvec.veryl" "dma:$tmp/chain.veryl") >"$tmp/log" 2>&1 || { tail -20 "$tmp/log"; exit 1; }
  verilator --cc --exe --build -Wno-fatal --top-module soc --Mdir "$tmp/obj" -CFLAGS "-O2 -std=c++20 -DWIDE -I$here -I$tmp/soc" \
    "$tmp/soc/gateware/soc.v" "$tmp"/soc/kernels/*/target/{matmul,pipe,dot,matvec,chain}.sv "$here/sim.cpp" >"$tmp/log" 2>&1 || { tail -20 "$tmp/log"; exit 1; }
  (cd "$tmp/soc/gateware" && "$tmp/obj/Vsoc" "${TRIALS:-200}") # where the memory's (empty) contents are
  exit
fi

# LiteX calls the open tools by these names.
mkdir "$tmp/bin"
# nextpnr 0.11.1 has timing for LUT4 only, and more than half of the LUTs LiteX's script leaves are smaller: it would
# place them without regard to their paths and report 110 MHz for a SoC that is at 75. scripts/veryl-lut4.v makes them LUT4.
# Without -nowidelut Yosys spends LUTs on fewer levels: 7165 LUT4 and 3122 multiplexers for the convolution of 4 kernels, not 4548 and 0.
cat >"$tmp/bin/yosys" <<EOF
#!/bin/sh
for script; do :; done
sed -i "s/^synth_gowin /synth_gowin -nowidelut /; s|^write_json|techmap -map $root/scripts/veryl-lut4.v\nopt_clean\nwrite_json|" "\$script"
"$root/build/veryl/venv/bin/yowasp-yosys" "\$@" || exit
"$(command -v ruby)" "$root/scripts/veryl-dsp-registers.rb" "\$(sed -n 's/^write_json *//p' "\$script")" # each register it takes frees a LUT too
EOF
chmod +x "$tmp/bin/yosys"
ln -s "$root/build/veryl/venv/bin/yowasp-nextpnr-himbaechel-gowin" "$tmp/bin/nextpnr-himbaechel"
if [ -n "${PADS:-}" ] && [ -z "${GOWIN_PACK:-}" ]; then
  echo "PADS=1 needs GOWIN_PACK: the gowin_pack that setup-veryl.rb installs leaves such registers switched off"
  exit 1
fi
ln -s "${GOWIN_PACK:-$root/build/veryl/venv/bin/gowin_pack}" "$tmp/bin/gowin_pack"
PATH=$tmp/bin:$(dirname "$(command -v "$python")"):$PATH
soc=${SOC:-$tmp/soc}
if [ ! -f "$soc/gateware/soc.fs" ]; then
  "$python" -W ignore "$here/soc.py" board "$soc" "${kernels[@]/#@/${COPIES:-sdram}:}" >"$tmp/log" 2>&1 || { tail -20 "$tmp/log"; exit 1; }
fi
cd "$tmp"
run=-$$-$RANDOM # until the board is loaded, the program of a run before, which had no time to end, may still send
firmware "$soc" "$tmp"
exec 9>"${TMPDIR:-/tmp}/veryl-board.lock"
flock 9
# The terminal opens the port at its speed before the SoC starts to send. Opened in the middle of the BIOS's banner, after
# tests/veryl/board had left it at 1000000 baud, the board's USB serial bridge sometimes stopped until it was plugged in again.
# litex_term wants a terminal. It answers the BIOS, which asks for a program once it has tested the SDRAM.
limit=$((90 + $(stat -c %s demo/demo.bin) / 9000)) # sending takes a second for about 11 KB
if [ "${CPU_VARIANT:-}" = minimal ]; then limit=$((limit + 900)); fi # which makes the layers' data and looks at their output
timeout $limit script -qec "$python -m litex.tools.litex_term --kernel demo/demo.bin --exit-on END$run $tty" "$tmp/raw" >/dev/null < <(exec 9>&-; sleep $limit) & # without the lock, which it would keep when this is through
term=$!
sleep 3
"$loader" -b tangnano20k "$soc/gateware/soc.fs" >"$tmp/log" 2>&1 || { cat "$tmp/log"; kill $term; exit 1; }
wait $term || true
tr '\r' '\n' <"$tmp/raw" >"$tmp/all"
awk '/Executing booted program/ { n = 0 } { line[n++] = $0 } END { for (i = 0; i < n; i++) print line[i] }' "$tmp/all" >"$tmp/log" # this run's
if grep -aq 'Memtest KO' "$tmp/all"; then
  echo "FAIL: this build's SDRAM does not pass the BIOS's memory test: its pins are not constrained. Build again with SEED=2"
  exit 1
fi
grep -aE '^(ok|FAIL|matmul|digits|layer|cnn|TEST)' "$tmp/log" || tail -20 "$tmp/log"
grep -aq '^TEST PASSED' "$tmp/log"
