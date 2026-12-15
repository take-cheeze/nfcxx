- The borrow checker's gate effects describe `std::string`'s iterators (`begin`, `end`, `cbegin`, `cend`, the same
  owned-source contracts as `std::vector`'s) and `std::ostringstream` with its inserters and `str()`
  (`scripts/pathb-stdio.effects`). The front end gives a system class with a virtual base (`std::ostream`) an opaque
  borrow layout and marks the constructor and destructor entry points lowering adds for it as `(system)`, so those
  contracts can be stated and trusted (docs/notes/pathb-borrowck.md, "C++ output streams").
