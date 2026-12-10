#!/usr/bin/env bash
# Build onnx-remote-hexagon-worker. The FastRPC stub comes from the tg_graph.idl that scripts/uopgen/targets/dsp_graph.rb
# emits (the same IDL every program's skel is built from), run through the Hexagon SDK's qaic; the wire protocol is onnxsim's,
# vendored in 3rd/onnx-remote-transport.
#
#   build.sh OUTDIR                              stage the sources in OUTDIR/src (needs HEXAGON_SDK_ROOT)
#   build.sh OUTDIR --board USER@HOST [--board-dir DIR] [--ssh-pass PASS]
#                                                and build natively on the board (g++, libcdsprpc), e.g. the Radxa Dragon Q8B
#                                                (Ubuntu, /usr/lib/aarch64-linux-gnu/libcdsprpc.so): DIR/onnx-remote-hexagon-worker
#   CXX=... CC=... LDFLAGS=... build.sh OUTDIR --cross
#                                                or cross-compile here (aarch64 g++ or the NDK's clang++; LDFLAGS: -L<dir of
#                                                libcdsprpc.so> -lcdsprpc): OUTDIR/onnx-remote-hexagon-worker
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
out=${1:?usage: build.sh OUTDIR [--board USER@HOST [--board-dir DIR] [--ssh-pass PASS] | --cross]}
shift
board="" board_dir="onnx-remote/worker-nfcxx" pass="" cross=0
while [ $# -gt 0 ]; do
  case "$1" in
    --board) board=$2; shift 2 ;;
    --board-dir) board_dir=$2; shift 2 ;;
    --ssh-pass) pass=$2; shift 2 ;;
    --cross) cross=1; shift ;;
    *) echo "unknown argument $1" >&2; exit 2 ;;
  esac
done
: "${HEXAGON_SDK_ROOT:?set HEXAGON_SDK_ROOT (qaic and incs/remote.h)}"
src=$out/src
rm -rf "$src"; mkdir -p "$src/incs/stddef"
ruby -e 'require ARGV[0]; print UopGen::DSPGraph.emit_tg_graph_idl' "$root/scripts/uopgen/targets/dsp_graph.rb" > "$src/tg_graph.idl"
(cd "$src" && "$HEXAGON_SDK_ROOT/ipc/fastrpc/qaic/Ubuntu/qaic" -I "$HEXAGON_SDK_ROOT/incs" -I "$HEXAGON_SDK_ROOT/incs/stddef" tg_graph.idl)
rm -f "$src/tg_graph_skel.c"   # (each program's skel is built by dsp_graph.rb)
cp "$here/remote_hexagon_worker.cpp" "$root/3rd/onnx-remote-transport/remote_transport.h" \
   "$root/3rd/onnx-remote-transport/remote_transport.cpp" "$src/"
cp "$HEXAGON_SDK_ROOT"/incs/*.h "$src/incs/"
cp "$HEXAGON_SDK_ROOT"/incs/stddef/*.h "$src/incs/stddef/"
cat > "$src/build_here.sh" <<'B'
#!/usr/bin/env bash
# compile the staged sources (on the board: native g++ against the system libcdsprpc)
set -euo pipefail
cd "$(dirname "$0")"
CC=${CC:-gcc} CXX=${CXX:-g++}
LDFLAGS=${LDFLAGS:--L/usr/lib/aarch64-linux-gnu -lcdsprpc}
$CC -O2 -c -Iincs -Iincs/stddef -o tg_graph_stub.o tg_graph_stub.c
$CXX -O2 -std=c++17 -c -I. -o remote_transport.o remote_transport.cpp   # (vendored as is: built without -Wall)
$CXX -O2 -std=c++17 -Wall -Iincs -Iincs/stddef -I. remote_hexagon_worker.cpp remote_transport.o tg_graph_stub.o $LDFLAGS \
  -o onnx-remote-hexagon-worker
echo "built $(pwd)/onnx-remote-hexagon-worker"
B
chmod +x "$src/build_here.sh"
echo "staged $src"
if [ -n "$board" ]; then
  ssh_cmd=(ssh -o StrictHostKeyChecking=no); scp_cmd=(scp -q -o StrictHostKeyChecking=no -r)
  [ -n "$pass" ] && ssh_cmd=(sshpass -p "$pass" "${ssh_cmd[@]}") && scp_cmd=(sshpass -p "$pass" "${scp_cmd[@]}")
  "${ssh_cmd[@]}" "$board" "rm -rf '$board_dir' && mkdir -p '$board_dir'" < /dev/null
  "${scp_cmd[@]}" "$src"/. "$board:$board_dir/" < /dev/null
  "${ssh_cmd[@]}" "$board" "bash '$board_dir/build_here.sh'" < /dev/null
elif [ "$cross" = 1 ]; then
  : "${CXX:?set CXX (and CC, LDFLAGS) for --cross}"
  bash "$src/build_here.sh"
  cp "$src/onnx-remote-hexagon-worker" "$out/"
fi
