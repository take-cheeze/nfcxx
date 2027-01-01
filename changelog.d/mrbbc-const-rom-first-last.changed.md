- mrbbc: the Strings of a frozen Array constant stay static when the program reads them through `CONST.first` or
  `CONST.last` (no argument, no block) and a String method that makes a new value (`EXTS.first.upcase`); until now only
  an index did. With an argument, on a Hash, or where the receiver may be another Array, `first` and `last` are as
  before. `docs/notes/mrbbc-pathb.md` ("Class data in static storage"), `tests/mrbbc/lower/const_rom_strings.rb`.
