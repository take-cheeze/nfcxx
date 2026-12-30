- mrbbc: `scripts/pathb-qbe-split.rb` builds a very large program through `tools/pathb-cg` with no C compiler and no assembler:
  the QBE IL in many files, written and compiled in parallel (the pinned Discourse world in 300 s, against 1,300 s and more
  through C), with the two dispatchers as tables of functions (`pathb-qbe-emit.rb --dispatch-tables`). A host build takes this
  route by itself from `MRBBC_SPLIT_BYTES` of IR and links without unused sections and without the symbol table
  (`MRBBC_KEEP_SYMBOLS=1`).
