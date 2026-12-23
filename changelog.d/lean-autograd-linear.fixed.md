- Proved autograd (`lean/Autograd`): time linear in the size of the graph. The parser's state and the adjoint table
  are arrays, the emitted code is consed and reversed once, and arrays and strings are updated in place; the proofs
  follow (`tabSet_get`, `push_code`). A 20000-node chain: 85 s before, 0.3 s now; a 96x96 convolution's gradient:
  1.8 s before, 0.1 s now. Output unchanged on the 285 programs onnxsim's tests send.
  docs/notes/lean-pathb.md, "Size".
