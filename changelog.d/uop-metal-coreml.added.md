- `render_metal` / `MetalModule` (`lib/uop/nfcuop_metal.*`): UOp graphs as Metal kernels, with matmuls of SIMD-group matrix products,
  in Float32 or with Float16 operands (`MetalOptions::fp16`, `half_inputs`; `docs/notes/uop-metal.md`).
- `render_coreml` / `CoreMLModule` (`lib/uop/nfcuop_coreml.*`): UOp graphs as Core ML ML Programs, for the Apple Neural Engine;
  `plan()` tells which device runs each operation (`docs/notes/uop-coreml.md`).
- `ANEModule` (`lib/uop/nfcuop_ane.*`, experimental): the same programs run on the Neural Engine through macOS's private framework.
  `CoreMLOptions::ane` writes a program for it alone: Float16 inputs and outputs, and the functions and Bool logic the ANE lacks.
