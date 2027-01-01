#!/usr/bin/env bash
# nfcxx-cuda-native.sh cpu|hexagon OUT SOURCE.c...: kernels written by hand (NFC_NATIVES of lib/cuda/cpu/nfcxx_kernel.h,
# docs/notes/cuda-cpu.md) built with the flags that the compiled kernels of that target get, as what NFCXX_CUDA_NATIVE takes: a
# shared object for cpu, an object for hexagon (there with the DSP's vector unit, HVX of 128 bytes and its IEEE floats).
# NFCXX_CPU_CC, NFCXX_CPU_NATIVE_HALF, NFCXX_HEXAGON_CC, HEXAGON_TOOLCHAIN, NFCXX_HEXAGON_ARCH and NFCXX_CUDA_FMAD are the driver's.
set -euo pipefail
[ $# -ge 3 ] || { echo "usage: $0 cpu|hexagon OUT SOURCE.c..." >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
target=$1 out=$2; shift 2
common=(-std=gnu11 -O2 -fwrapv -fno-strict-aliasing -fno-math-errno -fPIC -fvisibility=hidden -I "$root/lib/cuda/cpu")
[ "${NFCXX_CUDA_FMAD:-1}" = 1 ] && common+=(-ffp-contract=fast) || common+=(-ffp-contract=off)
half=()   # the processor's conversion of halves, as the driver's native_half has it
case "${NFCXX_CPU_NATIVE_HALF:-auto}:$(uname -m)" in
  0:*) half=(-DNFC_NATIVE_HALF=0) ;;
  1:x86_64) half=(-mf16c) ;;
  auto:x86_64) grep -qE '^flags\s*:.*\bf16c\b' /proc/cpuinfo 2>/dev/null && half=(-mf16c) ;;
esac
case $target in
  cpu) exec "${NFCXX_CPU_CC:-cc}" "${common[@]}" "${half[@]}" -shared -o "$out" "$@" -lm ;;
  hexagon)
    cc=${NFCXX_HEXAGON_CC:-${HEXAGON_TOOLCHAIN:+$HEXAGON_TOOLCHAIN/bin/}hexagon-clang} arch=${NFCXX_HEXAGON_ARCH:-v68}
    tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
    objs=() i=0
    for s in "$@"; do
      "$cc" "-m$arch" -G0 "${common[@]}" -mhvx -mhvx-length=128B -mhvx-ieee-fp -DNFC_TABLE=static -c "$s" -o "$tmp/$i.o"
      objs+=("$tmp/$i.o"); i=$((i + 1))
    done
    "$cc" "-m$arch" -nostdlib -r "${objs[@]}" -o "$out" ;;
  *) echo "$0: the target is cpu or hexagon" >&2; exit 2 ;;
esac
