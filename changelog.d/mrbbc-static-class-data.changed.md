- mrbbc: the method tables and the immediate-valued constants a class body defines at boot are records of the program's
  static data, linked into the class in place, instead of nodes on the heap (`mrbbc_def_rom`, `mrbbc_setconst_rom`). The Wio
  Terminal's rpg-maker-clone boot keeps about 13 KB less on its heap. `docs/notes/mrbbc-pathb.md` ("Class data in static
  storage"), `tests/mrbbc/lower/def_rom_chain.rb`, `tests/mrbbc/lower/const_rom_chain.rb`.
