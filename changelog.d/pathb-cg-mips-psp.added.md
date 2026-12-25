- `tools/pathb-cg -t mips_psp` and `scripts/pathb-ssa-build --target=mips_psp`: code for the PSP's Allegrex under
  `psp-gcc`'s EABI, from 32-bit Path B IR (mrbbc's `--value=4 --pointer=4`). rpg-maker-clone's RPG Maker 2000/2003 world
  comes out at 3,455,389 bytes, against 3,658,721 through C and `psp-gcc -Os`: the emitter fills the delay slots
  (5,857 of 40,711 stay empty) and clears a run of bits with `ins`. `tests/pathb-cg/cross.sh mips_psp` runs
  under PPSSPP. `docs/notes/pathb-psp.md`.
