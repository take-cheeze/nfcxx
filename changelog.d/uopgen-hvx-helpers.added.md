- `scripts/uopgen/targets/hvx_helpers.rb`: the C helpers the tinygrad fork's DSP renderer puts in front of a Hexagon kernel, in
  Ruby. They cover qfloat arithmetic and transcendentals, hf exp2, vector compares, the 32 x 32 transpose network, strided
  gathers, l2fetch boxes, the HMX tile ops and accumulator, and the hand kernels' helpers, assembled in the renderer's order.
  Their output matches the fork's over a grid of inputs and appears verbatim in kernels the fork generated
  (docs/notes/uop-hvx-helpers.md).
