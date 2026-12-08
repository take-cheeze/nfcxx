- mrbbc lowers pattern matching and `method_missing`. A case/in with no matching clause raises NoMatchingPatternError
  (MATCHERR), and array and hash patterns run `deconstruct`, `deconstruct_keys` and mruby 4.1's internal `__pat_values` and
  `__except` for Array, Hash, Struct and Data subjects. In a program that defines `method_missing`, a call of an undefined
  name runs it (explicit receiver, self call, `send`; a private one too, as in mruby 4.1), its `super` raises the name's
  NoMethodError, and `respond_to?` asks `respond_to_missing?`. `bin/mrbc_rb --mruby41` also fixes a case/in bug of the fork
  and mruby 4.1.0: with a variable subject, the clauses after the first read a register the peephole left unwritten. New
  `tests/bc2cpp/mrbbc_patterns_mm.rb` compares these with CRuby; new lower programs `method_missing_calls.rb` and
  `rterr/case_in_no_match.rb`; `respond_hash_missing_hook.rb` moves out of the error cases.
