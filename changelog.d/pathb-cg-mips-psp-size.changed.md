- `tools/pathb-cg -t mips_psp` writes smaller code: blocks that do the same, and the ends of blocks, are merged
  (cross-jumping); small branches that choose a value are `movn`/`movz`; the address of a frame slot and a small number
  take no saved register over a call. For every target, a store that both sides of a join end with is one store behind
  the join, a store that a later one writes over goes, and a value of one bit is compared with 0. rpg-maker-clone's
  RPG Maker 2000/2003 world goes from 3,474,421 loaded bytes to 3,353,501 (`psp-gcc -Os` on its C: 3,734,813).
  `docs/notes/pathb-psp.md`.
