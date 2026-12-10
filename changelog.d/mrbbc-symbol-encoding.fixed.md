- mrbbc Symbol and String encodings follow CRuby: an ASCII-only symbol's `to_s` is US-ASCII (it was UTF-8), a non-ASCII
  symbol keeps the encoding of the string it was made from, so `"\xC3\xA9".b.to_sym.to_s` stays BINARY, and the BINARY
  symbol of a UTF-8 name's bytes is a different symbol from that name's (not `==`, another Hash key, another `hash`).
  `String#to_sym` of invalid UTF-8 (or a US-ASCII string with a high byte) raises `EncodingError`, as CRuby does.
  `Array#join` starts US-ASCII when the first element is not a String (`[:a, 1].join`, `[].join`), as CRuby's
  `rb_ary_join` does. `tests/bc2cpp/mrbbc_symbol_encoding.rb`.
