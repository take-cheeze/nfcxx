- mrbbc: `inherited`, `method_added`, `singleton_method_added` and `prepended` of the program run at the definitions they are called for,
  and `prepend` calls a module's own `prepend_features`. `const_added` runs too, before `inherited`, as CRuby 4.0 does.
