- nfcast's SQLite machine is faster: 1.3 to 2.5 times slower than `sqlite3_step` on scans, down from 1.4 to 3; a recursive CTE went from 123 to 92 ms against SQLite's 37. Three changes did it:
  - consecutive instructions of SQLite's run in one call of its interpreter (a callback between instructions syncs the registers);
  - only the registers an instruction reads are checked before it;
  - `Delete` and the other cursor, counter and subtype instructions are described, so they no longer read and write every register.
  
  The shim's build stamp includes QBE's revision.
