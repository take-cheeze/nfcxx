- The C that `scripts/uopgen/vision/host.rb` makes is faster for filters of many steps: steps share a loop, the fields of a deinterlacer are made in
  the order in which they are read (4 threads now divide the work), and sums of products use `vpmaddwd`. On one thread `yadif`
  and `bwdif` take about 60% of the time they took, `w3fdif` and `super2xsai` less than half. docs/notes/uop-host-image.md.
