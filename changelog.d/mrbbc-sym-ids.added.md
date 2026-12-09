- `mrbbc_lower --sym-ids` passes the names of the symbol, ivar, constant, global and class-body def calls as indexes into one
  table (`mrbbc_symtab`, handed to the runtime by `mrbbc_symtab_init` at the start of `mrb_irep_0`) to the runtime's new
  `*_i` calls, most-used names first. On Thumb an index is a `movs`/`movw` immediate where a name's address took a
  literal-pool load. The default lowering is unchanged; `MRBBC_LOWER_FLAGS` passes flags to `tests/mrbbc/lower/run.sh`.
