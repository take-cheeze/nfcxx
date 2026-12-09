- mrbbc: `mrbbc_lower --prune-uncalled` leaves out the bodies (and their blocks) of the methods whose name the program
  never calls, names or spells, nor the natives (`--native-method`, `--keep-name`, `--keep-names=FILE`). The def stays,
  so `respond_to?` still sees the method; a call by a name built at run time raises NoMethodError. Nothing is pruned when
  the program makes Symbols at run time (`to_sym`, `intern`, `:"#{x}"`), and `--prune-uncalled=strict` also prunes
  nothing when a `send`-like call has a non-literal name.
