- mrbbc: the lowering's output no longer depends on the compiler that built `mrbbc_lower`. C++ leaves the order of a
  call's arguments and of the operands of `+` to the compiler, and gcc and clang take opposite ones; 30 expressions called
  two or more of the helpers that number things as they go (`symbol_data`, `sym_cstr`, `sym_ns_arg`, `sym_str_arg`,
  `send_ic`, and `Ctx::fresh` through `truthy`, `done_label`, `spec_word_copy` and `fast_body`'s `let`), so a lowerer built
  with clang numbered symbol items, inline cache cells, temporaries and labels in another order: 1419 lines of nfld's IR,
  102 of pathb-borrowck's and 2464 of 11748 lowerings of the suite's programs differed. Each of those calls is now made
  into a local first, in the order gcc had (`EVAL_ORDER`), so the IR of a gcc build is byte for byte what it was and a
  clang build's (libstdc++ or libc++) is the same. `tests/mrbbc/lower/eval_order.sh` builds the lowerer with clang++ as
  well, where there is one, and compares the IR of 14 programs that reach those expressions.
