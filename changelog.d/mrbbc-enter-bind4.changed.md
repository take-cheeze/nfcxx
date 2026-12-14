- mrbbc: a method whose frame is on the stack and bound by `mrbbc_method_enter_bind` keeps the frame right after its GC
  record and calls `mrbbc_method_enter_bind4(record, argv, argc << 2 | kw, desc)`, four arguments and none on the stack.
  The Wio Terminal world is about 12 KB smaller.
