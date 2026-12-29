- mrbbc reads a little-endian Integer of a String in place: `s.byteslice(at, 4).unpack1("V")` (and `v`, `L<`, `l<`, `Q<`, `q<`) makes
  neither the piece nor the format when `s` is a String and the place is inside it (WORD_LOAD in docs/notes/mrbbc-pathb.md).
  `mrbbc_lower --big-endian` is for a big-endian target, which `mrbrt.c` now refuses without `MRBBC_BIG_ENDIAN`.
  - nfld reads relocations so: a large link is about a tenth faster.
