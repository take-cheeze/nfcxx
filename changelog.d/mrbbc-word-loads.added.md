- mrbbc: `a, b, c = s.byteslice(at, 24).unpack("q<q<q<")` reads the words where they are, with one test of the place for all
  of them and no Array (WORD_LOADS), when nothing else reads the Array. nfld reads a relocation's three words this way.
- `MRBBC_KEEP_IR=1` makes `scripts/setup-mrbbc-scripts.rb` keep a helper's Path B IR next to it (`NAME.ir`).
