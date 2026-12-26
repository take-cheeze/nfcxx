- Path B: a `return`, `break`, `continue` or `goto` out of a `try` no longer runs the destructors of objects declared outside the `try` under
  its catch clauses. A destructor that threw there was caught by the wrong handler, and the objects were destroyed twice.
