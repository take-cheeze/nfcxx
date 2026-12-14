- mrbbc: native methods (mruby_compat) work with a runtime that frees by count (`MRBBC_RC`). The values the layer hands
  to native code (new strings, arrays, hashes, Floats, `mrb_funcall` and `mrb_yield` results, instance variables and
  constants) are kept in an arena, released when the method returns or at `mrb_gc_arena_restore`, as mruby's arena is; a
  native method's arguments and result are counted in the caller's frame. `run_native_gem.sh` takes the collector's flags
  in `NATIVE_GC_FLAGS`, and the runtime suite runs the native test under `MRBBC_RC` as well.
