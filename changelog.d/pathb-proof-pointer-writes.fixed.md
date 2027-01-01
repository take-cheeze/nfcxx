- `pathb-proof` proved false claims about values changed through a reference or a pointer: a write through one did not
  reach the local it pointed to, two parameters that may alias were taken to be distinct, and a struct copy left the
  destination's old value. Some claims that relied on that are no longer provable.
