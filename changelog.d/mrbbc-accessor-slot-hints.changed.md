- **Attribute accessors take their instance variable's slot under `--ivar-slot-hints`**: an `attr_reader` or `attr_writer` of a
  class passes the slot of its name in the class's layout (`mrbbc_getiv_s`, `mrbbc_setiv_s`), as an ivar site of its methods
  does, so the Wio build's `--no-ic --sym-ids --ivar-slot-hints` forms no longer look such variables up by name. The
  runtime checks the name at that slot, so an instance of a subclass (with a layout of its own) takes the lookup. Accessors
  of a module have no layout and keep it.
