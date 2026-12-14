- Path B borrow checker: `scripts/pathb-heap.effects` describes the global `operator new` and `operator delete`. A
  contract result may be `(external)`, a fresh allocation no local reaches, and `addr`/`external` arguments may be
  `void` or null. Summary inference finds external results and arguments, so allocators' `allocate` and `deallocate`
  verify, and placement new and delete are inferred from their bodies. A union whose members are all full-width
  scalars now requires its bytes, and a borrow of an empty class (an empty base) needs no declared subobject. The gate
  loads the heap effects. On the first-party census, verified inferred summaries rise from 35,723 to 52,420.
