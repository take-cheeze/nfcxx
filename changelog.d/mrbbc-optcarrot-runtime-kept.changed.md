- mrbbc runtime and lowering, optcarrot's remaining runtime costs (37.3 to 35.7 million instructions a frame with pathb-cg,
  37.2 to 35.7 with the C emitter; `docs/notes/mrbbc-pathb.md`): `send(*table[i])` of a name alone runs the method on the
  receiver's register (SPLAT_SELF) and the splatted Array moves in place (ARYCAT_ARG_INLINE); a run-time reader's kept
  lookup hands the accessor call its variable (ACCESSOR_KEPT; the readers' cells are per thread now); `rotate!(8)` of
  sixteen and a slice assignment of eight move the words in pairs; a block without parameters and a method with a rescue
  bind their parameters without `mrbbc_bind` (BIND_INLINE). Every short way is behind the tests of the kept answers; a
  computed send stays the dynamic path.
