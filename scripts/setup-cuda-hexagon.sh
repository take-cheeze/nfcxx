#!/usr/bin/env bash
# The DSP's side of NFCXX_CUDA_TARGET=hexagon (lib/cuda/cpu/hexagon, docs/notes/cuda-cpu.md) as objects in build/cuda-hexagon:
# the FastRPC skel of tg_graph.idl (the Hexagon SDK's qaic), skel.c and the scheduler. The runtime links them with a program's
# modules. Needs HEXAGON_SDK_ROOT and HEXAGON_TOOLCHAIN; NFCXX_HEXAGON_ARCH (default v68) is the DSP's architecture.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
: "${HEXAGON_SDK_ROOT:?set HEXAGON_SDK_ROOT (qaic, incs, the QuRT headers)}" "${HEXAGON_TOOLCHAIN:?set HEXAGON_TOOLCHAIN (bin/hexagon-clang)}"
arch=${NFCXX_HEXAGON_ARCH:-v68}
src=$root/lib/cuda/cpu out=$root/build/cuda-hexagon
mkdir -p "$out"
cp "$src/hexagon/tg_graph.idl" "$out/"
(cd "$out" && "$HEXAGON_SDK_ROOT/ipc/fastrpc/qaic/Ubuntu/qaic" -I "$HEXAGON_SDK_ROOT/incs" -I "$HEXAGON_SDK_ROOT/incs/stddef" tg_graph.idl)
cc=("$HEXAGON_TOOLCHAIN/bin/hexagon-clang" -c -O2 -fPIC "-mcpu=hexagon$arch" -G0 -fvisibility=hidden -fno-strict-aliasing -I "$out" -I "$src" -I "$src/hexagon"
    -I "$HEXAGON_SDK_ROOT/incs" -I "$HEXAGON_SDK_ROOT/incs/stddef" -I "$HEXAGON_SDK_ROOT/rtos/qurt/compute$arch/include/qurt"
    -I "$HEXAGON_SDK_ROOT/rtos/qurt/compute$arch/include/posix")
"${cc[@]}" -fvisibility=default -o "$out/skel_rpc.o" "$out/tg_graph_skel.c"
"${cc[@]}" -Wno-deprecated-non-prototype -o "$out/skel.o" "$src/hexagon/skel.c"
"${cc[@]}" -o "$out/kernel_rt.o" "$src/kernel_rt.c"
lib=$HEXAGON_TOOLCHAIN/target/hexagon/lib/$arch/G0/pic
printf '%s\n' "$HEXAGON_TOOLCHAIN/bin/hexagon-link" "$lib" "$arch" > "$out/toolchain.txt"
echo "cuda-hexagon: $out"
