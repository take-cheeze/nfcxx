- nfld: the compiled linker merges a megabyte of strings or more with a hash table in C (`scripts/nfld-codec.c`) in place
  of a Ruby Hash, with the same output: no String is made for a string of the input, and a lookup reads one slot. A debug
  link's merge takes 19 ms where it took 42 ms, the link 143 ms where it took 162 ms.
