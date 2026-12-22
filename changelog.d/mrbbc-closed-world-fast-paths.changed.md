- mrbbc: a program that calls a method named `eval`, or `alias_method` with two literal names, keeps its constant slots,
  closed constants, direct sends, class facts and call facts. `eval` of a String raises in a closed world, and that
  `alias_method` is an `alias`.
- mrbbc: `===` of two small integers (a `case` of event codes) compares in place (not under `--no-ic`), an instance variable
  site finds the variable of another object by the slot the last one had, and an explicit receiver's send cache answers
  another instance of the class without a lookup.
- mrbbc: a `new` of a class that is not proved, in a program of more than 16 `initialize` methods, calls the dispatcher
  instead of testing every one of them at the site.
- mrbbc: `--module-natives` also takes a send whose arguments the escape plan watches.
- mrbbc: `each_index` with a literal block is a loop in the caller, as `each` is.
- mruby_compat: `mrb_iv_get`, `mrb_iv_set` and an object's data pointer are found through inline caches, a native's record by
  the last ones called, and `mrb_get_args` of required `o`, `S`, `A`, `H`, `i` and `b` is resolved where it is written (not
  where code size matters: `NFCX_ARGS_INLINE`).
