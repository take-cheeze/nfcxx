- Borrow checker: a broad census over all 152 first-party C++ sources (`scripts/pathb-borrowck-census.sh`, one command, IR
  deleted after each file) found 14 errors in 8 files (one checker false positive, the rest conservative patterns fixed in the sources), 18 files
  that exited 2 and one checker crash, all triaged and fixed; now fixed. A constant-true loop test
  (`while (true)`, `for (;;)`) no longer has an exit edge, so a local returned from inside such a loop is not reported
  `missing-drop`. A call contract that names a struct the front end gave no layout (a `std::optional<std::string>` member)
  leaves its callee without a contract (a refusal at the call) instead of rejecting the whole program as malformed
  (exit 2). A call argument at a dynamic array index is refused instead of crashing the checker (`NoMethodError`).
  First-party sources that the checker is conservative about were initialized or copied (no behaviour change).
