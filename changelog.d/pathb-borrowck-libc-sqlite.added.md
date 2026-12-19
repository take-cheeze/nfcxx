- Path B borrow checker: contracts for `waitpid`, `mmap`, `munmap`, `fgets`, `realpath`, `strtol`/`strtoll`/`strtoul`/
  `strtoull` (and the glibc `__isoc23_` names), `strtod` and `strtof` (`pathb-libc.effects`), and for the SQLite C API
  that `lib/sqlcache` uses (`scripts/pathb-sqlite.effects`, loaded by the `-fborrowck` gate and the tally). New contract
  forms: `(init-opt T)` (an out argument that may be null), `(into K OFF (external))` (a pointer to library-owned
  memory, a connection or statement handle) and `(transient void)` (only the `SQLITE_TRANSIENT` destructor). The end
  pointer of `strto*` borrows its string. `docs/notes/pathb-borrowck.md`, "Library contracts for libc and SQLite";
  `tests/pathb-borrow/libc2/`. First-party `fwrite(v.data(), 1, v.size(), f)` calls on local non-const vectors and
  strings (`tools/bundle`, `tools/mrbbc`, `tools/mpy`, `tools/squirrelbc`, `tools/pathb-ptx-emit`) read the size first.
