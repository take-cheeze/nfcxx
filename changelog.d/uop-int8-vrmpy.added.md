- `nfcuop::DType::Int8`: the interpreter (wrapping, numpy's shift rule at width 8, saturating conversion from floats) and both C
  renderers handle it; `hir` and the numpy layer do not make it yet.
- `scripts/uopgen` renders int8 matmuls (`sum_k int32(a) * int32(b)` over int8 `a`, `b`) with HVX `vrmpy`, `B` packed 4 rows at a
  time with `vshuff`: 9,033 packets under qemu, against 35,550 for the int32 matmul (`docs/notes/uop-hexagon-measure.md`).
- `uopgen.rb --overlap=dma` double-buffers the rows each vector loop nest streams (copy of the next outer iteration started while this
  one computes), through a copy shim, so the schedule is checked bit for bit on the host and under qemu; the device DMA is not written.
- The Hexagon harness defines `__hexagon_memcpy_likely_aligned_min32bytes_mult8bytes`, which clang calls for large aligned copies.
