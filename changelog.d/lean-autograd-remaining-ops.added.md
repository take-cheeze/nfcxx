- The proved autograd (`lean/Autograd`) covers the rest of what onnxsim's hand-written gradient rules do: `Abs`, `Erf`,
  `Softplus` and scalar scale/shift as proved instructions, and, rewritten into proved instructions by the text
  layer, `LeakyRelu`, `Elu`, `PRelu`, `Max`, `Min`, `Clip`, `ReduceMax`, `ReduceMin`, `Where`, an `Index` operator
  (a table read: slices, pads, gathers, permutations), `Conv` with groups and over one spatial axis, pools with
  dilations and padding (a max never picks padding; an average can leave it out of the count), and `Gemm` with
  `alpha` and `beta`. Ties follow onnxsim's conventions: a maximum shares the adjoint among tied places, a clip
  passes none on its bounds.
