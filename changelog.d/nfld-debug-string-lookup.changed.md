- nfld: the place of a merged string is asked for by a named method (`StringPlaces#merged_at`), which the native build calls
  directly; `[]` on that class was looked up by name at each relocation of debug information. A debug link: 7% less
  processor time (195 ms to 186 ms).
