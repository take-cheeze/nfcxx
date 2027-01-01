- mrbbc: the lowering is faster on a large program, with the same output. The passes over a body's IR text (`expand_copies`,
  `fuse_symbol_operands`, `root_frame`, `pack_method_calls`, `fold_direct_unwind`) search for the lines they change and copy
  the rest in pieces where they read every line through a stream; the IR is written into a string (`IrText`,
  `tools/mrbbc/mrb_lower_irtext.hpp`) and not a `std::ostringstream`; a body's decoded instructions are read in place, not
  copied by each reader; `stk_prepare` makes a body's escape flow once; and the type facts' data flow copies a program point's
  facts only when an arrival changes them. Lowering nfld (`scripts/nfld.rb` and its parts, a 106 MB IR) takes 15.4 billion
  instructions where it took 28.5 (callgrind).
