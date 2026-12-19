- Path B borrow checker: reference members, `[[nfcxx::external]]` fields and open summaries
  (`docs/notes/pathb-borrowck.md`, "Reference members", "External fields", "Open summaries").
  - The C++ frontend marks each reference member of a struct (`(borrow-held (struct "N") OFF)`). A summary's
    `(held K OFF MODE)` says that a method reads or writes the object a member of argument K refers to. The body
    reaches it as a region of the caller's memory, and each call checks that access through the pointer the member
    holds. Inference offers these and keeps the ones the body uses, each written only if the body writes it.
  - `[[nfcxx::external]]` (a new EDG attribute, `3rd/edg` bumped) marks a pointer member, also a union member, that
    holds external memory only: a pointer loaded from it is external memory. A store of a local's address into it is
    the error `external-field`, and a `memcpy` over it is refused.
  - A summary may be `(open)` instead of `(closed)`: the callee may also touch external memory (globals, objects
    external pointers reach). Callers check it as a closed one, and inference uses it for a body that touches external
    memory.
