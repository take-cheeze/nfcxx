- mrbbc type flow (`IVAR_SET`, `docs/notes/mrbbc-pathb.md`): `instance_variable_set` of a computed name in a receiver
  other than self leaves type flow on: the variables of the receiver's class family have no kind, or those of every
  class when the receiver's class is not known.
