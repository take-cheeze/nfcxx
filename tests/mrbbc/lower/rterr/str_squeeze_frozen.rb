# squeeze! of a frozen String is FrozenError even when nothing would change (CRuby's str_modify first)
s = "abc".freeze
s.squeeze!("x")
