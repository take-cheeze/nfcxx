- Path B borrow checker: summaries of pointer members are checked against bodies and inferred
  (`docs/notes/pathb-borrowck.md`, "Pointer members").
  - `(loaded K OFF)` results: a getter returns the pointer argument K holds at OFF, also a pointer member of a union.
    The caller gets back what it stored there.
  - `(into K OFF (loaded J OFF))`: a copy constructor copies an argument's pointer members (libstdc++'s deque iterator),
    and a `begin()` those of an iterator within an argument (`deque::begin()`).
  - `(into K OFF (from-arg J OFF2 KIND))`, a new into source: a constructor binds a reference or pointer member to an
    argument, which the caller lends for as long as the object holds it.
  - Inference offers `external` for struct pointees, so a function storing its argument into an `[[nfcxx::external]]`
    field takes it as external memory.
- nfcast: `Value::o` is marked `[[nfcxx::external]]` through `NFCAST_EXTERNAL`, which only nfcxx's front end enables.
