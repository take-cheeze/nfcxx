- mrbbc type flow (`RUNTIME_WRITERS`, `docs/notes/mrbbc-pathb.md`): type flow stays on with `attr_writer` and
  `attr_accessor` of names known at run time in a class's body (the variables of that class and its family have no kind),
  and with run-time accessors made in a `def self.` of a class.
