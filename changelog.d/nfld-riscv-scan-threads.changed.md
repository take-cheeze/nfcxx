- nfld on RISC-V: the relocations that need nothing beside their own word are sorted out by threads, object by object, and the
  output of a static program is written by every processor instead of two (a static C++ link: the scan 62 ms to 40 ms, the
  write 71 ms to 50 ms). The build ID of a RISC-V output is another one than before for the same inputs.
