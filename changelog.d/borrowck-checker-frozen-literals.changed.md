- The borrow checker freezes its string literals, so it allocates less: about 14% less time under CRuby and 6% under its
  native build, with the same output.
