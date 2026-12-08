- mrbbc's lowered methods are smaller: each function's unwind checks jump to one exit (`mrbbc_unwinding`, no arguments at
  the call), a block site's break check is one call (`mrbbc_block_site`), a method's entry and parameter bind are one call
  (`mrbbc_method_enter_bind`), the VM's `R[a] = R[a] OP R[a+1]` operators and GETIDX pass one register (`mrbbc_binop_at`,
  `mrbbc_getidx_at`), and HASH and ARRAY literals are one call (`mrbbc_hash_lit`, `mrbbc_ary_lit`). Under
  `--no-ic --shared-dispatch`, a send or self call of constant counts and no block is one call of five or four arguments
  (`mrbbc_find_call`, `mrbbc_find_self_call`) whose result -2 is the unwind check. The Wio firmware (rpg-maker-clone
  `WIO_MRBBC=1`) loses about 410 KB. `tests/mrbbc/lower/run.sh` takes `MRBBC_LOWER_FLAGS`, and CI runs the suite with the
  Wio's dispatch.
