- `scripts/uopgen/targets/dsp_graph.rb`: the Hexagon graph program emitter of the tinygrad fork's DSP path, in Ruby. It covers
  the call reordering, the region plan (weights blob, liveness arena, VTCM placement, HMX/HVX overlap, recurrent state,
  vgather tables), `graph.h` and the kernels, the skel and client sources, the SDK build and the `tghx` artifact.
  `tools/hexagon-llm/common/dump_dsp_capture.py` records a capture from the fork, and three captures replay to the fork's
  output byte for byte (docs/notes/uop-dsp-graph.md).
