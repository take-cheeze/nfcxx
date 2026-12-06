- `nfcuop::render_hexagon` renders UOp graphs (and so ONNX models read by `Graph::from_onnx`) as freestanding C for a Hexagon
  DSP: a static arena, `int32_t` indices, and `Int32` loop nests whose innermost dimension runs in 32-lane HVX vectors with a
  scalar tail, including the vector accumulator of a matmul's reduction. `HexagonModule` builds the program with clang
  (`-mv68 -mhvx`), compiler-rt's Hexagon division and square-root helpers (`scripts/setup-hexagon-rt.sh`) and
  `tests/hexagon/flatlink.rb`, and runs it under qemu-hexagon. `tests/uop/test_hexagon.cpp` checks it against the
  interpreter bit for bit; `docs/notes/uop-hexagon.md`.
- `tests/hexagon/flatlink.rb` links the extended-immediate forms clang emits for larger programs: `R_HEX_11_X` loads and
  stores, `R_HEX_6_X` on shifted-register stores and `add(Rs,add(Ru,##))`, `R_HEX_8_X` on `combine` and
  `add|sub|and|or(##,asl|lsr(Rx,#))`.
- `tests/hexagon/flatlink.rb` links two more forms clang-19 emits: `R_HEX_8_X` on a duplex whose high sub-instruction is
  `Rx = add(Rx,##)`, and `R_HEX_6_X` on absolute-set stores `memb|memh|memw|memd(Re=##) = Rt`.
