- mrbbc: a send that the lookup resolves to an `attr_reader`, `attr_writer` or `attr_accessor` reads or writes the instance variable at the
  call site through that site's inline cache, rather than calling the accessor's uncached body (miura1729's "accessor inlining"). The runtime's
  `check_arity` moves its error path out of line. A loop of accessor calls runs in 30% fewer instructions.
  `docs/notes/mrbbc-pathb.md` ("Accessors at their call sites"), `tests/mrbbc/lower/accessor_inline.rb`.
