- mrbbc runtime and lowering: a Symbol block (`words.map(&:upcase)`, `users.map(&:name)`) keeps what its Symbol was found to be
  for a kind of receiver (a builtin, a case mapping, the program's method of a class) instead of searching the name tables for
  every element, and a call with keywords no longer interns the keyword names at every call, compares its few keys in place,
  and does not build the Hash of the keywords that nothing reads after `KEYEND` (`--no-kw-rebuild-elide` keeps it). By
  instruction counts, `map(&:upcase)` of four Strings falls from about 34,000 to about 2,700 and a call with two keywords from
  about 2,650 to about 1,420 (see `docs/notes/mrbbc-pathb.md`).
