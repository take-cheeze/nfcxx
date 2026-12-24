- The proved autograd (`lean/Autograd`) differentiates more: ONNX broadcasting for `Add`/`Sub`/`Mul`/`Div`, `Expand`,
  `ReduceSum` (`sumTo`), `Div`, `Reciprocal`, `Sqrt`, `Log`, and `Gemm` (rewritten to transposes, a product and a
  sum). `backward_correct` covers the new instructions; the adjoint of broadcasting is proved for any rank.
  `tests/lean-pathb/autograd/run.sh`, and a workflow (`.github/workflows/lean.yml`) that runs the Lean suites.
