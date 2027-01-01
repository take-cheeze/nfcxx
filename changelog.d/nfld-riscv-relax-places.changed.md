- nfld: RISC-V relaxation asks less often where a byte went (`riscv_place`: once for a label, one walk for a section's
  relocations) and the compiled linker's search is a function of `scripts/nfld-codec.c`: a static C++ link's processor time
  went from 239 to 213 ms on one processor, with the same output.
