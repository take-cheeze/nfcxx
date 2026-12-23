#!/usr/bin/env bash
# Kernels of tests/veryl/hls as peripherals of a LiteX SoC (scripts/veryl_litex.py).
#   tests/veryl/litex/run.sh                      over the SoC's bus in Verilator, without a CPU
#   TTY=/dev/ttyUSB1 tests/veryl/litex/run.sh     on a Tang Nano 20K: builds LiteX's SoC for it (VexRiscv, SDRAM), loads it into
#                                                 SRAM with $LOADER and runs firmware.cpp on its CPU. The flash is not written
# The SoC takes about 8 minutes to place and route; SOC=DIR keeps it there and uses it if it is already built. SEED=N is
# nextpnr's.
# Skips unless scripts/setup-pathb.sh and setup-veryl.rb have run and $PYTHON (default python3) has litex (on the board also
# litex-boards, litedram, the VexRiscv, picolibc and compiler-rt packages, meson, ninja and a riscv64-unknown-elf-gcc in PATH).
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
[ -z "$tty" ] || command -v riscv64-unknown-elf-gcc >/dev/null || { echo "skip: no riscv64-unknown-elf-gcc"; exit 0; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
kernels=()
for k in matmul:64 pipe:64 dot:32; do # 32 elements are too few for dot
  name=${k%:*}
  ruby "$root/scripts/pathb-dump.rb" --ir "$here/../hls/$name.cpp" >"$tmp/$name.ir"
  ruby "$root/scripts/pathb-veryl-emit.rb" --top="$name" --depth="${k#*:}" "$tmp/$name.ir" >"$tmp/$name.veryl"
  dma=
  if [ "$name" = matmul ]; then dma=dma:; fi # it copies by itself as well
  kernels+=("$dma$tmp/$name.veryl")
done

if [ -z "$tty" ]; then
  # one kernel with lanes as well
  ruby "$root/scripts/pathb-dump.rb" --ir "$here/../hls/wide.cpp" >"$tmp/wide.ir"
  ruby "$root/scripts/pathb-veryl-emit.rb" --top=matvec --depth=a=64,x=8,y=8 --lanes=a=4,x=4,y=2 --unroll=4 "$tmp/wide.ir" >"$tmp/matvec.veryl"
  (cd "$tmp" && "$python" -W ignore "$here/soc.py" sim "$tmp/soc" "${kernels[@]}" "dma:$tmp/matvec.veryl") >"$tmp/log" 2>&1 || { tail -20 "$tmp/log"; exit 1; }
  verilator --cc --exe --build -Wno-fatal --top-module soc --Mdir "$tmp/obj" -CFLAGS "-O2 -std=c++20 -DWIDE -I$here -I$tmp/soc" \
    "$tmp/soc/gateware/soc.v" "$tmp"/soc/kernels/*/target/{matmul,pipe,dot,matvec}.sv "$here/sim.cpp" >"$tmp/log" 2>&1 || { tail -20 "$tmp/log"; exit 1; }
  (cd "$tmp/soc/gateware" && "$tmp/obj/Vsoc" "${TRIALS:-200}") # where the memory's (empty) contents are
  exit
fi

# LiteX calls the open tools by these names.
mkdir "$tmp/bin"
# nextpnr 0.11.1 has timing for LUT4 only, and more than half of the LUTs LiteX's script leaves are smaller: it would
# place them without regard to their paths and report 110 MHz for a SoC that is at 75. scripts/veryl-lut4.v makes them LUT4.
cat >"$tmp/bin/yosys" <<EOF
#!/bin/sh
for script; do :; done
sed -i "s|^write_json|techmap -map $root/scripts/veryl-lut4.v\nopt_clean\nwrite_json|" "\$script"
exec "$root/build/veryl/venv/bin/yowasp-yosys" "\$@"
EOF
chmod +x "$tmp/bin/yosys"
ln -s "$root/build/veryl/venv/bin/yowasp-nextpnr-himbaechel-gowin" "$tmp/bin/nextpnr-himbaechel"
ln -s "$root/build/veryl/venv/bin/gowin_pack" "$tmp/bin/gowin_pack"
PATH=$tmp/bin:$(dirname "$(command -v "$python")"):$PATH
soc=${SOC:-$tmp/soc}
if [ ! -f "$soc/gateware/soc.fs" ]; then
  "$python" -W ignore "$here/soc.py" board "$soc" "${kernels[@]}" >"$tmp/log" 2>&1 || { tail -20 "$tmp/log"; exit 1; }
fi
cd "$tmp"
"$python" -m litex.soc.software.demo.demo --build-path "$soc" --with-cxx >"$tmp/log" 2>&1 # for its Makefile and linker script
cp "$here/main.c" demo/main.c
echo "#include \"$here/firmware.cpp\"" >demo/hellocpp.cpp
make -C demo BUILD_DIR="$soc" WITH_CXX=1 >"$tmp/log" 2>&1 || { tail -20 "$tmp/log"; exit 1; }
exec 9>"${TMPDIR:-/tmp}/veryl-board.lock"
flock 9
# The terminal opens the port at its speed before the SoC starts to send. Opened in the middle of the BIOS's banner, after
# tests/veryl/board had left it at 1000000 baud, the board's USB serial bridge sometimes stopped until it was plugged in again.
# litex_term wants a terminal. It answers the BIOS, which asks for a program once it has tested the SDRAM.
timeout 60 script -qec "$python -m litex.tools.litex_term --kernel demo/demo.bin --exit-on END $tty" "$tmp/raw" >/dev/null < <(sleep 60) &
term=$!
sleep 3
"$loader" -b tangnano20k "$soc/gateware/soc.fs" >"$tmp/log" 2>&1 || { cat "$tmp/log"; kill $term; exit 1; }
wait $term || true
tr '\r' '\n' <"$tmp/raw" >"$tmp/log"
if grep -aq 'Memtest KO' "$tmp/log"; then
  echo "FAIL: this build's SDRAM does not pass the BIOS's memory test: its pins are not constrained. Build again with SEED=2"
  exit 1
fi
grep -aE '^(ok|FAIL|matmul|TEST)' "$tmp/log" || tail -20 "$tmp/log"
grep -aq '^TEST PASSED' "$tmp/log"
