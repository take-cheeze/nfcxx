- mrbbc: with `--sym-ids` the static-name table of computed sends is left out (the symbol table is checked instead), and
  `RECV_GUARD`'s class words are one array instead of an 8-byte global each. On rpg-maker-clone's Wio world: 17.6 KB less
  QSPI image and 488 bytes less static RAM.
