- `scripts/uopgen/targets/xdna_sched.rb` schedules AIE2P code and allocates its registers, and `xdna_map_asm.rb` makes the
  element-wise kernels of the XDNA2 launches with it: 2 to 4 times faster than the C++ ones with the same bits, a middle
  layer of PLaMo 3 4% (16 rows) to 6% (32 rows) faster. `XDNA_MAPS=cc` keeps the C++ (`docs/notes/uop-xdna-isa.md`).
