- `tools/onnx-remote-workers`: the onnx-remote Hexagon cDSP and AXCL workers, moved from onnxsim. The Hexagon worker's FastRPC
  stub is generated from the IDL `dsp_graph.rb` emits (`hexagon/build.sh`, qaic; built natively on the board), so it cannot
  drift from the programs' skels. The wire protocol stays onnxsim's: `3rd/onnx-remote-transport` vendors its transport at a
  pinned commit (`check.sh` compares), and the workers report `protocol_version` for onnxsim's conformance check. CI compiles
  both workers against SDK stubs.
