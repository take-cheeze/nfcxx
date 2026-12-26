- Proved arithmetic for onnxsim (`lean/Arith`): polynomials in symbolic sizes (sum, product, exact division, equality,
  order), right for every value of the sizes, and the range of a 32-bit accumulator of an integer matrix product or
  convolution, with a test for wrap-around that is exact; the number of passes of a Loop; places of tensors in memory
  that never overlap while both are alive; chains of reshapes and transposes as one operator; the accumulators that a
  32-bit float rescales to another output than exact arithmetic; equal values of two graphs; layers with
  constants folded into their weights; and a bound on the difference of two networks, carried from layer to layer; and
  layers whose constants differ by rounding alone. `Nfcxx.provedCall` is the entry of a library with this
  and the autograd. New runtime call `leanrt_call_string_here` runs a request on the caller's stack, without a thread.
  docs/notes/lean-pathb.md, "Proved arithmetic".
