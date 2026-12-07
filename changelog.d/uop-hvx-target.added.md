- `scripts/uopgen/targets/hvx.rb` describes the HVX vector forms the Hexagon renderer emits (the UOp op and dtypes, the C, and a Ruby
  semantics per lane); `render.rb` selects instructions from it. `uopgen.rb --describe-target=hexagon` writes each form with its cases,
  and `test_hexagon` checks every form's semantics against the interpreter and its C on the host and under qemu-hexagon.
- `uopgen.rb --prefetch` adds `l2fetch` prefetches to HVX loop nests: the data of the next outer iteration at the top of each one, and
  the first before the loops. `docs/notes/uop-kernel-script.md`, `docs/notes/uop-hexagon-measure.md`.
- `flatlink.rb` relocates `Rd = add(##u32,mpyi(Rs,Rt))`, which clang-19 emits for the prefetch address of a tiled matmul.
