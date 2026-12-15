- mrbbc: a constant set to a frozen literal Array, Hash or String of immediates, or to a frozen Array or Hash of String
  literals the program never changes (a closed-world taint of the constant's reads proves it), is an object of the
  program's static data instead of the heap's. The Wio Terminal's rpg-maker-clone boot keeps about 4 KB less on its heap.
  `docs/notes/mrbbc-pathb.md` ("Class data in static storage"), `tests/mrbbc/lower/const_rom_objects.rb`,
  `tests/mrbbc/lower/const_rom_strings.rb`.
