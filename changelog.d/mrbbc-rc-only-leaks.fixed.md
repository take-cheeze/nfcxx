- mrbbc: under `--rc-counts` the counts held by frames run high in fewer places, so `MRBBC_RC` frees more by count: the
  argument-vector and temporary slots release what a store replaces, a call nested in a branch releases the register it
  wrote, a lowered method's result register is released even when the method returned the same word (`self`), an inline
  instance-variable store releases the old value, and a literal run's MOVE of the same word no longer keeps a count.
  Objects are no longer kept in a C frame's slot under `MRBBC_RC` (their counts were never released). Over the lowering
  suite the objects the counts left unreachable fall from 544,578 to about 74,000.
