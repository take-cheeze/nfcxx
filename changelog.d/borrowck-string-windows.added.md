- The Path B borrow checker accepts a buffer that `snprintf` filled read back as a string. A new call effect,
  `(counted-write-str char K)`, says the callee writes a NUL-terminated string that ends within the first `K` bytes
  (`scripts/pathb-stdio.effects` uses it for `snprintf`; the checker, the QBE emitter and its oracle parse it alike). With a
  constant positive count the checker records a *string window*: a `cstr` read (`strlen`, a `std::string` built from the
  buffer) needs no zeroed buffer, byte 0 reads as initialized, and any write that may reach the window, a count of zero, a
  dynamic count or a join with a path without the string takes the fact away. A read of the other window bytes one by one is
  refused, not an `uninitialized` error. `begin()` and `end()` of a by-value `std::initializer_list` parameter now borrow the
  callee's copy (as `std::vector`'s constructor from a list needs), instead of being refused as `owned returned alias requires
  a borrowed source`; returning such a pointer is refused. The census of first-party refusals is in
  `docs/notes/pathb-borrowck.md` ("Refusals on first-party code").
