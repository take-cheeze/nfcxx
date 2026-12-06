- `tests/uop/perf/bench_hexagon.cpp` and `scripts/hexagon-qemu-profile.rb` count the packets nfcuop's Hexagon programs execute
  under qemu-hexagon (a cycle count without stalls), for scalar, HVX and tiled variants checked against the interpreter;
  `docs/notes/uop-hexagon-measure.md` has the results. Two surveys: `docs/notes/transfer-compute-overlap.md` (schedulers that
  overlap transfer with compute) and `docs/notes/npu-formalization.md` (formal NPU descriptions for compilers).
