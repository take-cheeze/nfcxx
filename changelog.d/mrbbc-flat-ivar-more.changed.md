- mrbbc: flatten more instance-variable accesses to `mrbbc_getiv_f`/`mrbbc_setiv_f` by tracking methods defined with
  `OP_METHOD` + `OP_DEF` (`wide_def`, used for classes with >= 256 child ireps), falling back to `g_class_chain` for
  qualified superclass paths (`OP_GETMCNST`), and checking `ivar_flat_slot_body` inside `emit_inline_call`.
