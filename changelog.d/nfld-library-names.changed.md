- nfld: the compiled linker looks a shared library's name up in the library's own hash table (`DT_GNU_HASH`) when a file
  asks for it, instead of listing every name of every library first: reading the files of a C++ link takes a fifth to a
  third less processor time (`docs/notes/nfld.md`).
