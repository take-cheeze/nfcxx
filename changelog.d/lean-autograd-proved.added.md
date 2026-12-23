- A proved reverse-mode autograd in Lean (`lean/Autograd`, `onnx_autograd`): `backward` emits the gradient of a
  straight-line tensor program (`Add`, `Sub`, `Mul`, `Neg`, `Identity`, `Exp`, `Tanh`, `Sigmoid`, `Relu`, `MatMul`,
  `Transpose`) as ONNX nodes, and `backward_correct` proves that the gradients are the transpose of the derivative, for
  every shape-checked program, in every commutative ring. The proved function is the one that runs: nfcxx compiles it
  as a program and as a shared library. `tests/lean-pathb/autograd/run.sh`.
- Lean frontend: a `String → String` entry can be built as a shared library for a host program
  (`scripts/lean-pathb-run.sh -l OUT.so`, `leanrt_call_string`; a panic fails the call instead of ending the host).
  `String.toNat?` and `String.toInt?` link without GMP, and `lean-pathb-run.sh` shows the exporter's error when the
  export fails. docs/notes/lean-pathb.md, "Library entry".
