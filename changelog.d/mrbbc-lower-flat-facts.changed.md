- mrbbc: the lowering is faster on a large program, with the same output. The type facts of a program point (register -> kind) are
  one sorted array (`RegFacts`, `tools/mrbbc/mrb_lower_regfacts.hpp`) where they were a `std::map`, the data flow that computes
  them finds the instruction of a pc in an array by pc, and the DEF_ROM marker pass reads the functions' text once. Lowering nfld
  (`scripts/nfld.rb` and its parts, a 106 MB IR) takes 30.8 billion instructions where it took 40.6 (callgrind).
