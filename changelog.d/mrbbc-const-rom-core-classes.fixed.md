- mrbbc: the Strings of a frozen Array or Hash constant were made static (read-only) in a program that changes a core
  class in a way `const_rom_strings_kept` did not read, and a write through the changed method then faulted:
  `String.prepend M` (Array, Hash too), a `class_eval`/`module_eval`/`class_exec` block or `define_method` on a core
  class, `alias`/`alias_method` of a builtin name, `class Object::String`, `S = String; class S`, a top-level
  `include M`. One whole-program test (`core_methods_changed`) now keeps every constant on the heap in such a program,
  and also when a value class redefines a core method (`Array#each`) or Object/Kernel/the top level defines a name
  builtins send on their own (`to_s`, `==`, `hash`). A builtin that compares a container's items (`[obj, CONST[0]].sort`,
  `CONST.any?(obj)`, `a - CONST`) now taints the argument of the program's `<=>`, `==`, `===`; a `to_str` that returns
  one of the Strings is not followed. No program of the test corpus or nfld loses a static constant.
  `docs/notes/mrbbc-pathb.md` ("Class data in static storage"), `tests/mrbbc/lower/const_rom_strings_core*.rb`.
