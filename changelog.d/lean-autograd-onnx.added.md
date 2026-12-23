- Proved autograd: the library takes an ONNX slice as it is and answers with ONNX nodes (`lean/Autograd/Onnx.lean`,
  `Emit.lean`), so a caller only serializes and writes down. onnxsim's bridge went from 2020 lines to 540.
- Lean frontend: instance parameters of lifted lambdas are resolved from their call sites (`instParams`), `Except`'s
  `bind`/`pure` as parameters are recognized, and equality through an unnamed instance no longer calls a non-closure
  (`leanrt_beq_via`). docs/notes/lean-pathb.md, "The ONNX slice in, ONNX nodes out".
