- mrbbc: the Strings of a frozen Array or Hash constant were made static (read-only) although the program changed one
  through a nested value: `CONST.partition { ... }[1][0] << "!"`, `x = [CONST]; x[0][0] << "!"`, a `zip`, `each_slice`,
  `group_by` or a Hash's `to_a`, `list[0]` of a parameter, a block's `return` or `break` value, a local a block wrote,
  `+str`, `super`'s value, a Proc called as `f[x]`, a Hash's default block; the write then faulted. The taint
  (`const_rom_strings_kept`) now follows values that hold the constant's Strings at any depth, and what it does not know
  keeps the constant on the heap. A few constants lose the static storage (`table[CONST[i]]` in a program with a lambda);
  a flat Array's block parameters and `first`/`min`/`find` are elements only now, so some gain it
  (`LIST.any? { |p| name.start_with?(p) }`). `report_facts` (`--report-all`) reads `--no-const-rom` and `--no-def-rom`
  too. `docs/notes/mrbbc-pathb.md` ("Class data in static storage"), `tests/mrbbc/lower/const_rom_strings_nested.rb`.
