- mrbbc: with the default backend the dispatchers by a method's or a block's number (`mrbbc_user_call_kw`, `mrbbc_user_yield`) are
  jump tables: `scripts/pathb-qbe-emit.rb` writes a dense run of tests of one number against constants, each of whose arms leaves
  the function, as the IL's `jtab` (`Fn#dispatch_run`). A call through the dispatcher is 17 instructions where it was about 45.
  `docs/notes/mrbbc-pathb.md` ("pathb-cg against the C backend on optcarrot"), `tests/mruby/pathb-edge/dispatch_table.ir`.
