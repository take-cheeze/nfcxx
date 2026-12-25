- `scripts/pathb-ssa-build --gc-data`: the IL without the unit's own objects that nothing in it names (a C compiler
  leaves an unreferenced static object out; `tools/pathb-cg` writes what it is given). 78 KB of rpg-maker-clone's PSP
  world, where mrbbc's lowering names every symbol in a string of its own beside the blob of all names.
