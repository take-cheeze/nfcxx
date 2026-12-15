- mrbbc: under the precise roots (no MRBBC_GC_CONSERVATIVE, no counting) the mruby compatibility layer's arena is a GC root,
  so a native method's values held only in C locals survive a collection until it returns or restores the arena, as under
  mruby. A wasm build needs this: its locals are not in memory, so the conservative scan cannot see them. Under Emscripten the
  runtime builds without fibers (its swapcontext does not switch), so Fiber.new raises NotImplementedError.
