- qbemir, tiering: a function's address taken in a function tiered after it was the address of its MIR code, not of
  its stub, so a pointer to it compared unequal to the same function's address taken elsewhere. Only a direct call
  goes to the MIR code now (`callitemof`). `tests/qbe-mir/il/fnaddr_tier.ssa`; docs/notes/qbe-mir.md, "Tiering".
