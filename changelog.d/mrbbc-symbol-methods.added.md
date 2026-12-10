- mrbbc lowers more of CRuby's Symbol: `name` (frozen) and `id2name`, `upcase`, `downcase`, `capitalize` and `swapcase`
  (a Symbol in the name's encoding), `[]` and `slice` (a String), `<=>` (nil against a non-Symbol) with `clamp`, `succ`
  and `next`, `casecmp` and `casecmp?` (nil against a non-Symbol) and `encoding`, called directly or as a Symbol block
  (`map(&:succ)`). `String#<=>` (CRuby's byte order, then length, then the encoding order of equal non-ASCII bytes),
  `String#succ` and `next` (ASCII alphanumerics with CRuby's carries) and `Integer#succ` and `next` are lowered with
  them. `tests/bc2cpp/mrbbc_symbol_methods.rb`.
