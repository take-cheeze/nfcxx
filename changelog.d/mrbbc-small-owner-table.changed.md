- mrbbc: on a small target the method-owner table takes 8 bytes a range instead of 12, and the stack-object layout cache
  holds 32 entries; `mrbbc_yield` no longer carries the frame of a Method call.
