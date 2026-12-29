- lean: `tests/lean/mutants/run.py` seeds 22 wrong edits into the Lean definitions, one at a time, and records what catches each:
  the 16 in proved code stop a proof; of the 6 in the text layers (which no theorem covers) three were caught by nothing at
  first. Added for them: two ONNX cases with attributes (`Gemm` `transB`, `ReduceMean` without `keepdims`), `hflip` and `vflip`
  alone in the vision cases, and written answers (`cases.want`) for the arith and vision suites, which had compared two builds
  of the same sources with each other only. `lean/Spec/README.md`, "Seeded bugs".
