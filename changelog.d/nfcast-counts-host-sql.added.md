- nfcast: a count build also counts, in the SQLite bytecode machine, the keys of seeks and index deletes, the arguments of built-in
  functions that read them whole, the rows `Delete` removes and the bytes of trigger and foreign key sub-programs; native functions
  and host objects of an embedding program report their own bytes with `State::report_bytes` (a no-op in the default build).
