- mrbbc: under `--sym-ids` every symbol name the lowered program knows is a ROM symbol: its id is fixed, its name and a
  name-sorted index are static data, and interning one is a binary search, so these names take no heap. Only names first
  made at run time go into the RAM symbol tables. `mrbbc_symtab_init` takes the count and the index.
