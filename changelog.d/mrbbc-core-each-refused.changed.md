- mrbbc: a program that defines `each` in Array, Hash or Range themselves is refused by the lowering (`CORE_EACH`):
  mruby's `map`, `select`, `inject` and the rest call it, and the runtime's builtins do not. An `each` of a subclass
  or of a program class is unaffected.
