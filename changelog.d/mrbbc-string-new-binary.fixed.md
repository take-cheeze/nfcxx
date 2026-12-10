- mrbbc runtime: `String.new` without a source String is ASCII-8BIT, as in CRuby, so a byte buffer built from it takes
  `<<` of binary Strings with high bytes instead of raising `Encoding::CompatibilityError`. `String.new` now takes the
  `encoding:` and `capacity:` keywords (`tests/mrbbc/lower/string_new_binary.rb`).
