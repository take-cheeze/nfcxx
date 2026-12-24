- mrbbc: `CORE_FIRST` also answers `<<`, `getbyte`, `setbyte`, `bytesize` and `clear` with no lookup, and with `--no-core-natives` the names that a
  native defines on another class (`File#size`). The runtime refuses a native method of such a name on a core class.
- mrbbc: an Array with an Integer index is read and written inline also in a program that defines `[]` or `[]=`, and a
  receiver guard reads the class word inline (not with `--shared-dispatch`).
- mrbbc: a call the escape analysis follows, and one whose value a Float operator reads, take a receiver guard too, and a
  guarded `attr_reader` or `attr_writer` reads or writes the slot of the class the guard found.
