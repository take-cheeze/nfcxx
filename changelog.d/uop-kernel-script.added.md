- `nfcuop::render_script` renders a UOp graph with a kernel generator script: the graph goes out as JSON (`nfcuop::graph_json`), the
  script (Ruby, Python or any command, by its extension) writes the C program in a line protocol, and `CModule` or `HexagonModule` runs it, so code-generation changes need no rebuild of
  the library. `scripts/uopgen` is `render_c` and `render_hexagon` ported to Ruby (`scripts/uopgen/uopgen.rb`) and writes the same source; its `--tile=N` adds register
  tiling of HVX vector reductions (N matmul rows per reduction loop, the shared row loaded once). `NFCUOP_KERNEL_SCRIPT` (and
  `NFCUOP_KERNEL_SCRIPT_ARGS`) makes the numpy layer's C back end use a script for static programs. `docs/notes/uop-kernel-script.md`.
- The `uop-hexagon` CI job refreshes the apt index before installing (its first run failed on a stale `qemu-user-static` package).
