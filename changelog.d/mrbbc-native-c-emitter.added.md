`scripts/pathb-c-emit.rb`, the C backend of the mrbbc lowering, has a native mrbbc build (`pathb-c-emit` in
`MRB_SCRIPT_LIST`; `bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=pathb-c-emit`). `scripts/mrb.rb` runs it when
it is fresh, and `tests/mrbbc/lower/run.sh` resolves it once for `MRBBC_BACKEND=c`, as it does the QBE emitter: 8 ms a
program against 135 ms, and the C-backend pass took 134 s locally instead of 215 s, with the same results.
- Its world, `tests/bc2cpp/run_pathb_c_emit.sh` (`worlds-mrbbc.list`), compares it with CRuby byte for byte on IR lowered
  from the lowering suite's programs (LP64 and ILP32), on the IR of the emitter itself and of `pathb-qbe-emit.rb`, and on
  the refusal and error paths.
- The lowering now takes `Integer#times` without a block where the next call consumes the Enumerator (`n.times.all? { }`,
  `n.times.map { }`, `n.times.to_a`, ...), as the Array `0...n`. Any other use is still refused.
- `count(obj)` on an Array or a String works in a program that defines a `count` of its own.
- The mrbbc CI job builds the native C emitter along with the QBE emitter.
