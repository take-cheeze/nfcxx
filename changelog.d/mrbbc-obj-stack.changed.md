- mrbbc: a `C.new(args)` of a simple initializer whose instance a method only passes to accessors and to methods that only read it is made in a
  slot of the method's C frame (`mrbbc_new_stack`) instead of the heap; any call the lookup resolves to another method, and any store, return or
  operator, first moves it to the heap (`mrbbc_stk_escape`), and a callee that moved it hands the copy back (`mrbbc_stk_fix`). The objects stay at
  one address, so the ivar and send caches hit: a Vec2 micro-benchmark runs in 25% fewer instructions with half the heap objects.
  `docs/notes/mrbbc-pathb.md` ("Objects kept on the stack"), `tests/mrbbc/lower/obj_stack.rb`.
