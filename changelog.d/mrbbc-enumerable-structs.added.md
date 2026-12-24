- mrbbc: more of CRuby's core runs. A class that includes Enumerable, and a Struct, answer Enumerable's methods with and
  without a block (`--no-enumerable-mixin` leaves them out for size); `Struct.new(keyword_init: true)`, `Enumerator.new(size)`,
  `Range.new`, `Hash.new(capacity:)`, `Set#flatten`, `String#dump`, `lines(chomp:)`, `step(by:, to:)` and others are
  builtins; an argument converts with `to_str`, `to_ary`, `to_int` and `to_hash`; and an exception has its `name`,
  `receiver`, `key` and `result`.
