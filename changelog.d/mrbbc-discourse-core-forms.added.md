- mrbbc lowers more core forms the Discourse census refused: `start_with?(*prefixes)` and `end_with?(*suffixes)` with a
  splat (and of a Symbol, as CRuby's Symbol#start_with?), `String#squeeze` and `squeeze!` of character sets,
  `String#codepoints`, a self call's `respond_to?(name, include_all)` and Kernel `hash`,
  `Integer(x[, base], exception: false)` and `Float(x, exception: false)`, and Kernel `putc`
  (`tests/mrbbc/lower/str_affix_splat.rb`, `kernel_conv_exception.rb`, `respond_to_self.rb`, `kernel_putc.rb`).
- `respond_to?` follows CRuby: a private or protected method of the program answers true only with a truthy include_all
  (it answered true either way, as the pinned mruby does). `Integer()` and `Float()` raise CRuby's TypeError for nil,
  true, false, a Symbol, an Array and the other values with no conversion, and use CRuby's messages for a bad radix
  (`invalid radix N`) and an empty Float String. `Float()` reads CRuby's grammar: underscores between digits, a leading
  or trailing point.
