- Path B borrow checker: a lambda that captures `this` (`[this]`, or `[&]`/`[=]` naming a member) now has a closure layout, with the
  captured object marked as a reference member, so a library algorithm with a `[this]` comparator or predicate, a `std::function`
  over such a closure and a local closure of a member function are checked instead of refused. A `std::function` that holds `this`
  still cannot be returned, stored in a member, a global, a container, the heap or an exception, or passed to a callee that may
  keep it (`tests/pathb-borrow/closures2/`).
  A frame that makes such a closure is now guarded by `MayFree`: it refuses calls that may allocate, free, destroy or call program code (the program may replace `operator new`/`delete`),
  by default and with a structural check of the library call's mangled name; see "A callee that frees the object" in `docs/notes/pathb-borrowck.md`.
  A function in a program header marked as a system header (`#pragma GCC system_header`, a `-isystem` directory) is no longer trusted as a library function by name: the back end marks `(user-system)` the system functions outside the compiler's include directories, and the checker analyses them by body.
  The system/non-system decision uses the physical file (#line and linemarkers cannot fake a toolchain header); a preprocessed .ii input is analysed conservatively by body.
