- mrbbc: `scripts/pathb-qbe-split.rb` builds a very large program through `tools/pathb-cg` with no C compiler: the QBE IL in many
  files, written, compiled and assembled in parallel (the pinned Discourse world in 300 s, against 1,300 s and more through C),
  with the two dispatchers as tables of functions (`pathb-qbe-emit.rb --dispatch-tables`).
