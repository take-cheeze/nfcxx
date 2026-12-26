- `scripts/uopgen/targets/xdna_isa.rb` models the timing of the AIE2P core of XDNA2 NPUs (operand cycles, units, word
  formats, delay slots, hardware loops) from the tables of AMD's open compiler, and checks compiled core programs against
  it: 400 of this project's pass. A step toward generating the kernels without Peano (`docs/notes/uop-xdna-isa.md`).
