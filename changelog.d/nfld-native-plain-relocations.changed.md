- nfld: the compiled linker applies the plain x86-64 relocations (R_X86_64_64 and R_X86_64_32 against a known address, and
  the 32-bit ones against merged strings) in a function of `scripts/nfld-codec.c`, and the Ruby loop only the others: a debug
  link went from 88 to 80 ms and a PIE link from 61 to 57, with the same output.
