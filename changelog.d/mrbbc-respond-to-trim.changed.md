- `scripts/mrbbc-used-builtins.rb --literal-respond-to`: a trimmed runtime whose program asks `respond_to?` only of names it
  wrote links the core method lists cut to those names (another name raises NotImplementedError). A `super` no longer links
  the reflection of classes when the program has no `instance_methods` of its own, and the script reads a large IR in a
  second instead of a minute.
