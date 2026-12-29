- mrbbc: the lowering is faster again on a large program, with the same output. A trial of a versioned region or loop
  (`ver_version`) computes the type facts of the copy alone, not of the whole body with the copy after it (nothing but the
  seed enters a copy; the whole body is still used where an Array-elements site is open or the body has more than 256
  registers); an instruction's operands and the registers `reg_use` answers with are lists with room in the object
  (`mrb::SmallVec`, `tools/mrbbc/mrb_rite.hpp`), not a `std::vector` each; a line of IR built with a chain of `+` is
  allocated once; a body's text is cut back in place (`IrText::cut`) and handed on without a copy; and `frame_needs_tail`
  searches a body twice, not five times. Lowering nfld takes 10.2 billion instructions where it took 14.7 (callgrind), and
  `scripts/pathb-borrowck.rb` 8.0 where it took 12.1.
