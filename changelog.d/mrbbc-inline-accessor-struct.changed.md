- **Flat ivar slots for class accessors and inline fast path in `mrbbc_guard_run`**: under `--no-ic --sym-ids --ivar-slot-hints`,
  `lower_accessor`, `emit_accessor_inline`, and `emit_accessor_guarded` emit `mrbbc_getiv_f`/`mrbbc_setiv_f` (omitting the
  ivar symbol argument, layout checks, and `mrbbc_method_frame(0)` for readers) when the owner/guarded classes and all
  subclasses in the closed world agree on the flat slot index; `mrbbc_guard_run` also checks the hinted ROM slot directly
  on the already-verified `MObj` before falling back to `mrbbc_getiv_s`/`mrbbc_setiv_s`.
