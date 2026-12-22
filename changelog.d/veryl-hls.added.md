- C++ to Veryl (prototype): `scripts/pathb-veryl-emit.rb` turns a Path B function into a state machine, checked in Verilator by
  `tests/veryl/hls/run.sh`; `docs/notes/veryl-hls.md`. Operations chain within a cycle and straight-line inner loops are pipelined.
