- mrbbc: a `send`, `__send__` or `public_send` of a literal name no longer turns the type facts off (LITERAL_SEND): it
  is the call of that name, whose methods take anything in the flow, unless the name is a rebinder's or one of the send
  guard's. `Struct.new` of more than fourteen literal members has static accessors, and `enum_for(__method__)` is read
  as the literal it is. DOOM Ruby's renderer has type flow with these.
