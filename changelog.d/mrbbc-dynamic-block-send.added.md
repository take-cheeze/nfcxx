- mrbbc forwards blocks through `send`, `__send__` and `public_send` calls whose
  method name is known at runtime, preserving method visibility and block exits.
