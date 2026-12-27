- `-fborrowck` checks some files in half the time. The search for a function's summary no longer repeats, for each candidate, what one run
  of the function shows for all of them, and a store, a move or a call that changes many bytes alike is one step.
  The checker's CPU time for `tools/squirrelbc/sq_lower.cpp` went from 4.8 to 2.5 s, and for `lib/ast/nfcast_nodes.cpp` from 34 to 28 s.
  Checks of functions whose locals are only partly set take less time too: asking for the states of a run of bytes no longer makes a new
  list for each byte.
