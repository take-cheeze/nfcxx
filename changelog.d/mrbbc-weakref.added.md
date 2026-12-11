- mrbbc runtime (`tests/mrbbc/runtime/mrbrt.c`): weak references (`mrbbc_weakref_new`, `mrbbc_weakref_get`,
  `mrbbc_weakref_alive`). A reference does not keep its object alive and reads nil once the object is collected; the
  free of an object clears its references through a header bit, so an object nobody weakly refers to pays nothing
  (`docs/notes/mrbbc-weakref.md`, `tests/mrbbc/runtime/weak_test.c`). The Ruby-level `WeakRef` is not wired yet.
