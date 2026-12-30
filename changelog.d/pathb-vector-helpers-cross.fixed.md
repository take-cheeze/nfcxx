- Path B: the vector helpers of IL made for another machine's Linux (`PATHB_QBE_TARGET=arm64` or `rv64`) are compiled
  by that machine's GNU C++, not the host's, whose object the program could not load (`scripts/pathb-cc.rb`).
  `tests/pathb-jit/cases.sh` runs `vector_ops` and `vector_values` for arm64 and riscv64 now.
