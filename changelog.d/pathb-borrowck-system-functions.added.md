- Path B borrow checker: functions declared in a system header carry a `(system)` head (with `NFCXX_PATHB_BORROW=1`).
  One with a declared contract is trusted, as a callee without a body is: its body is not checked, and with
  `--emitted-only` neither is what only it reaches. `scripts/pathb-string.effects` states contracts for `std::string`'s
  constructors, destructor, assignment, append, observers and `operator+`, so a `std::string` program is checked in
  full and a `c_str()` pointer that outlives its string fails the build.
- A call argument naming constant data (a string literal) no longer makes a summary not closed.
- The frontend registers a C++ temporary that no call makes (an empty `allocator()` default argument) before its
  first use, which had refused every function constructing a `std::string` from a literal.
