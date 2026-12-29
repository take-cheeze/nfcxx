#!/usr/bin/env bash
# smp.cpp on four harts of qemu-system-riscv32, built by nfcxx --target=rv32 -march=rv32imac. Skips without the emulator or a
# toolchain (RV32_PREFIX, scripts/pathb-rv32.rb).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../.." && pwd)
prefix=${RV32_PREFIX:-riscv32-none-elf-}
for need in qemu-system-riscv32 "${prefix}gcc" "$root/build/pathb/cmake/bin/cpfe"; do
  command -v "$need" >/dev/null || { echo "skip: no $need"; exit $((${PATHB_CG_REQUIRE:-0})); }
done
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
"$root/nfcxx" --target=rv32 -march=rv32imac -O2 -fno-exceptions -fno-rtti -nostartfiles -nostdlib -T "$here/smp.ld" "$here/start.S" "$here/smp.cpp" -lgcc -o "$tmp/smp"
timeout 60 qemu-system-riscv32 -machine virt -smp 4 -bios none -nographic -kernel "$tmp/smp"
