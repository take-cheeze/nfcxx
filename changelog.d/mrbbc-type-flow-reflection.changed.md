- mrbbc type flow (`IVAR_SET`, `RUNTIME_READERS`, `METHOD_BUILTIN`, `docs/notes/mrbbc-pathb.md`, "Type flow"): type flow stays
  on with `instance_variable_set` of a literal name (that variable has no kind) or of a computed name in self (no variable
  of self's classes has one), with `attr_reader` of names known at run time in a class's body (a call with no argument on
  that class's instances gives anything), and with `method(:[]=)` and the other element, comparison and counting
  builtins. optcarrot's bundle is built with `closed_requires: true` and has type flow: a frame is 35.2 million
  instructions (35.7 before).
