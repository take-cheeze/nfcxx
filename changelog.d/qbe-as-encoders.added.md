- `tools/qbe-as/arm64-encode.h` and `riscv64-encode.h`: headers that encode arm64 and riscv64 instructions from values, with no text and nothing to
  link, as `x86-encode.h` does for x86-64. The assembler uses them itself.
- `tools/qbe-as` refuses `prfm` of operations 24 to 31 with an index register, as GNU as does.
