- mrbbc: a String literal that is the right operand of `==` (or of the builtin `!=`) no longer makes a new String when the
  left operand is a String. The lowered `EQ` compares the bytes with the literal's data (`mrbbc_eq_strlit`). Any other
  left operand still gets a new String, which its `==` may keep. The runtime's allocator has a frameless fast path that
  takes a pooled block and zeroes it inline. String `==`, `String#[]`, `getbyte`, `check_mutable` and cached constants
  also take shorter paths. The native pathb-ssa-structurize helper now runs in 0.56 s instead of 1.18 s on a 1.5 MB SSA
  input, against 1.16 s for CRuby. llvm-to-pathb, pathb-wgsl-emit and pathb-borrowck are 20 to 40% faster.
  `docs/notes/mrbbc-pathb-speed.md` ("String literal comparisons and the allocator"),
  `tests/mrbbc/lower/string_literal_compare.rb`.
