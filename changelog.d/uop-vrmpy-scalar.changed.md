- `scripts/uopgen` renders int8 matmuls with `vrmpy(Vu.ub, Rt.b)`: the `A` word is the scalar operand, so there is no `vsplat` per
  `vrmpy`. `B` is packed as `B + 128` and each row's accumulators start at `-128 * sum_k A[i, k]`, so the result is unchanged bit for
  bit. 6,756 packets under qemu instead of 9,033 (`docs/notes/uop-hexagon-measure.md`).
