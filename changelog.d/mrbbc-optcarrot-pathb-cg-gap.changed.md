- mrbbc: optcarrot's frame with pathb-cg (the default backend) is 48.8 million instructions, down from 55.4 million, against 46.4 million
  with the C backend (48.0 million before): 5 % apart where it was 15 %, and 254 fps against 252 at 600 frames (203 against 248 before). The lowering marks its slow ways (`(unlikely)` as a statement,
  the IL's `rare`), fast code branches on a comparison itself, tests `x + 1`'s overflow and an Array's index with one comparison each,
  and its results go behind the call's test for an unwinding; a class's family is one comparison; a run-time accessor's body is made at
  its call. `scripts/pathb-c-emit.rb` takes `i2p` and the hints. `docs/notes/mrbbc-pathb.md` ("pathb-cg against the C backend on
  optcarrot"), `tests/mrbbc/lower/fast_entry_edges.rb`.
