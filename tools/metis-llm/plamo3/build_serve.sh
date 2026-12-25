#!/usr/bin/env bash
# Build plamo3_serve (plamo3_serve.cpp) on the card's host: no Python, only g++ and the Voyager SDK's C runtime.
#   build_serve.sh OUT      AXELERA=<dir with include/axruntime and lib/libaxruntime.so> (the SDK's site-packages/axelera)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
transport=${TRANSPORT:-$here/../../../3rd/onnx-remote-transport}
: "${AXELERA:?set AXELERA to the directory holding include/axruntime and lib/libaxruntime.so}"
${CXX:-g++} -O3 -std=c++17 -mavx2 -mfma -mf16c -pthread -I "$AXELERA/include" -I "$transport" \
  "$here/plamo3_serve.cpp" "$here/host_kernels.cpp" "$here/card_dma.cpp" "$transport/remote_transport.cpp" \
  -L "$AXELERA/lib" -Wl,-rpath,"$AXELERA/lib" -laxruntime -ldl -o "$1"
