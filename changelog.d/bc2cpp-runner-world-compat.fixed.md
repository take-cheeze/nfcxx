- bc2cpp: the mruby-hosted compiler (`scripts/bc2cpp`, both the bytecode runner and the self-AOT image) compiles the
  script worlds again: the element-name scan steps with `Integer#step` (the runner's mruby has no `Range#step`), the
  literal-table leaf parses integers without `Integer(..., exception: false)` (mruby reads the keyword Hash as a base),
  and the runner's `StringScanner` has `scan_until` and `peek`. `pathb_wgsl_emit` and `pathb_ir_opt` generate byte for
  byte the C++ and bytecode CRuby generates.
