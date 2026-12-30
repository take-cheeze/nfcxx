- mrbbc type flow (`COMPUTED_SEND_GUARD`, `docs/notes/mrbbc-pathb.md`, "Type flow"; `--no-send-guard` turns it off): a
  computed `send`, `__send__` or `public_send` no longer turns type flow off. The methods it may select take parameters of
  no kind, and the runtime refuses a computed send of a name the facts rely on reading in the program's text
  (`instance_variable_set`, `method`, `inject`, `initialize`, `allocate`, ..., and `new`, `require`, `include`, the `attr`
  family and `instance_variable_get` when the receiver has no method of the program's of the name) with a
  NotImplementedError. Such a program ran before, without type flow: `--no-send-guard` lowers it that way.
