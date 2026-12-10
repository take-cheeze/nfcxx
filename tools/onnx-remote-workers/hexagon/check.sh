#!/usr/bin/env bash
# Host checks of the Hexagon worker without the SDK: it compiles (syntax) against test/stub's remote.h / tg_graph.h, and the
# stub declares every method of the tg_graph.idl that scripts/uopgen/targets/dsp_graph.rb emits (the real tg_graph.h is
# qaic's output from that IDL: build.sh).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
${CXX:-g++} -std=c++17 -fsyntax-only -Wall -Wextra -I "$root/3rd/onnx-remote-transport" -I "$here/test/stub" \
  "$here/remote_hexagon_worker.cpp"
echo "ok   remote_hexagon_worker.cpp compiles against test/stub"
methods=$(ruby -e 'require ARGV[0]; puts UopGen::DSPGraph.emit_tg_graph_idl.scan(/^\s*long (\w+)\(/).flatten' \
  "$root/scripts/uopgen/targets/dsp_graph.rb")
for m in open close $methods; do
  grep -q "tg_graph_$m(" "$here/test/stub/tg_graph.h" || { echo "FAIL test/stub/tg_graph.h lacks tg_graph_$m"; exit 1; }
done
echo "ok   test/stub/tg_graph.h declares open close $(echo $methods)"
