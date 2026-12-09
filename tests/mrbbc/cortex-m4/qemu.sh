#!/usr/bin/env bash
# Runs a Cortex-M4F test ELF (startup.c and cortex-m4.ld; tests/mrbbc/lower/run.sh with MRBBC_TARGET=cortex-m4) on
# qemu-system-arm's mps2-an386 (a Cortex-M4 board) with semihosting: the program's stdout and stderr are this script's,
# and its exit status (newlib's exit through semihosting) is this script's. MRBBC_QEMU_TIMEOUT (seconds, default 120)
# bounds a run; a run that hits it exits 124.
#
#   tests/mrbbc/cortex-m4/qemu.sh PROGRAM.elf
set -u
if [ $# -ne 1 ]; then
  echo "usage: $0 PROGRAM.elf" >&2
  exit 2
fi
exec timeout "${MRBBC_QEMU_TIMEOUT:-120}" qemu-system-arm -M mps2-an386 -nographic -monitor none -serial none \
  -semihosting-config enable=on,target=native -kernel "$1"
