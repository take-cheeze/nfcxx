mrbbc's mruby compat layer: `mrb_const_defined(M, mod, name)` sees a constant a host set with `mrb_const_set` (it asked
only for classes and host constants) and looks in `mod` and its ancestors as mruby does (it ignored `mod`), and
`mrb_obj_value(M->object_class)` is Object (it was nil). rpg-maker-clone's `--timeout_ms` sets `TIMEOUT_MS` on Object
and its frame reads it back: the mrbbc desktop build never saw it and ran until it was killed.
