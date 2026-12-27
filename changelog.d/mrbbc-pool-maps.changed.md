- mrbbc: the conservative collector's pool keeps its mark, used and owner bits in maps beside the cells, so a sweep touches only the dead
  objects that own a buffer (about half the time on Discourse's pages), and a small Hash keeps its pairs in its own cell.
