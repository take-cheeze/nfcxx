- mrbbc: the lowering no longer reads past the end of an inlined method's register map. `Ctx::reg_index` asked the map for
  every register of the caller, so a caller with more registers than the method it inlines read heap bytes behind the map
  when the name it looked for was no register (the slot of an immediate, `x + 1` on the runtime's path). The bytes read were
  only compared with that name and could not equal it, so the lowered code is the same; an address sanitizer build shows the
  read (`tests/mrbbc/lower/call_inline_imm_regs.rb`).
