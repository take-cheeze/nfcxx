- mrbbc: the lowering writes a symbol's name as a string of its own (`mrbbc_symN`) only where something names it. With
  the names in one blob (`--sym-names`) most were left over, which a C compiler dropped and `tools/pathb-cg` kept:
  78 KB of rpg-maker-clone's PSP world.
