- `scripts/uopgen` has `--dma=udma` (Hexagon v68+). The double-buffered copies of `--overlap=dma` go to the user DMA engine:
  linear descriptors in a static ring, `dmstart`/`dmlink` to start the next tile before computing the current one, and `dmwait`.
  qemu-hexagon 8.2.2 cannot decode these instructions, so off Hexagon (and with `NFC_UDMA_MODEL`) the program carries a model of
  the engine. The model copies each descriptor only at the wait, which catches a read before its wait. `tests/uop/test_hexagon.cpp`
  runs the model against the interpreter on the host and under qemu, and builds the device form (compile, assemble, link) without
  running it. This has not run on a device; see `docs/notes/uop-kernel-script.md`, "The user DMA engine".
