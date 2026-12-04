- mrbbc compiles four more pinned Discourse files whole and unchanged and matches CRuby on them: `lib/color_math.rb`,
  `lib/base62.rb` and `lib/gaps.rb` (`tests/bc2cpp/mrbbc_discourse_numeric.rb`, 774 comparisons) and `lib/text_cleaner.rb`
  (`tests/bc2cpp/mrbbc_discourse_text.rb`, 675 checks). New lowering and runtime support: blockless `Array#minmax`,
  `each_char.with_index.to_h`, `Regexp::IGNORECASE`/`EXTENDED`/`MULTILINE`, and `downcase`/`upcase`/`capitalize`/`swapcase`
  (and bang forms) with CRuby's `:ascii`, `:turkic`, `:lithuanian` and `:fold` options; a non-ASCII character those do not
  map raises NotImplementedError.
