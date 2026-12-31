- mrbbc type flow (`METHOD_COMPUTED`, `docs/notes/mrbbc-pathb.md`): `method(name)` of a computed name leaves type flow on,
  behind the computed send's guard: the methods it may name take anything, and the runtime refuses a guarded name where
  it makes the Method.
