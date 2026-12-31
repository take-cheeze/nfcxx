- mrbbc type flow (`INIT_HELPERS`, `docs/notes/mrbbc-pathb.md`, "Type flow"): an instance variable counts as set by `initialize`
  when every path through the body stores it, also through the methods it calls on self (the one method the object can have by
  the name; a literal option such as `reset(mapping: false)` selects the arm of `opt.fetch(:mapping, true)`), a block a builtin
  of a literal runs at once, and past an `eval` of a String, which raises. A read in such a body is not nil where every path
  has stored the variable. `MRBBC_FLOW_INIT=Class` says where self escapes; `MRBBC_FLOW_STATS` counts each class's variables
  with a kind.
  - Fixed: a store that a `rescue` of `initialize` may skip no longer proves the variable set (`CLASS_POOLS`), and a `super`
    that runs a module's `initialize` no longer counts what the superclass's sets; a prepended module's voids the class's own.
