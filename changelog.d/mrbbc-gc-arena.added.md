- mrbbc: a GC arena for C code under the precise roots (`mrbbc_gc_arena_save`, `_restore`, `_push`, `_auto`); the
  mruby compatibility layer keeps a native method's new objects in it, as mruby does, so its gems run without the
  conservative collector (which cannot see wasm's locals). Under Emscripten the runtime builds without fibers.
