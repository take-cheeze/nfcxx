- Path B borrow checker: a temporary made on one branch of `?:`, or in the right operand of `&&` or `||`, is checked,
  not refused. The checker tracks EDG's guard flag and, at joins, keeps the object's state over the paths where the
  flag is 0 and over those where it is 1, so the destructor under the flag's test runs on a made object (`docs/notes/pathb-borrowck.md`, "C++ destructors").
- Summary inference drops into effects that fail at a return (`contract-into-mismatch`) and tries the rest, so a
  move constructor that copies one member and resets another gets a summary.
- `scripts/pathb-libc.effects`: contracts for `exit`, `time`, `__cxa_guard_acquire`/`release`/`abort` and
  `dlopen`/`dlsym`/`dlerror`/`dlclose`. `scripts/pathb-string.effects`: `strspn` and `strcspn`. A null pointer constant
  passes the memory-argument ABI check.
