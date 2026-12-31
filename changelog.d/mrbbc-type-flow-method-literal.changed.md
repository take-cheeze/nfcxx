- mrbbc type flow (`METHOD_LITERAL`, `docs/notes/mrbbc-pathb.md`, "Type flow"): `method(:name)` and `public_method(:name)` of a
  literal name that only methods of the program have no longer turn type flow off. The methods of the name take parameters of
  no kind, as for a `&:name`. A computed name, a builtin's name and a computed `send` still turn it off.
