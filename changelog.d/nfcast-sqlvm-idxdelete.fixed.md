- nfcast: the SQLite bytecode machine writes back the key registers of `IdxDelete` before SQLite runs it. A key it had computed
  itself (an index on an expression) was left stale, and SQLite found the entry only by searching the whole index.
