- Borrow checker: a method that reads or writes through a plain pointer member (`int *p; int get() const { return *p; }`,
  `Box::next()`, a struct pointee read field by field) now gets an inferred summary, `(held K OFF MODE)` on the pointer member,
  the form that covers reference members. The caller checks the pointee at the call: the pointer the member holds must be
  known (a null, uninitialized or unknown pointer is refused), its pointee live and initialized (a local that went out of
  scope, an uninitialized local and a vector element a growth moved are errors), and it takes part in the overlap check with
  the other arguments. The body is verified against the summary: it may not rebind the member (a store, a copy, a call that
  may write it is refused), free or leak the pointee, or follow a second pointer. One level only; arithmetic on the member and
  a pointer loaded from the pointee have no summary, as before. Functions that already had a summary keep it unchanged.
