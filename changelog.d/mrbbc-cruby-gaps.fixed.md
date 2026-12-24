- mrbbc: six results that differed from CRuby.
  - `Integer#round`, `floor`, `ceil` and `truncate` (and `Float`'s) take negative digits, with `half:` and for a Bignum;
    `floor` and `ceil` take digits at all (`15.round(-1)` was 15, `15.floor(-1)` a NoMethodError).
  - `instance_variable_get`, `_set`, `_defined?` and `remove_instance_variable` of a computed name reach the program's own
    variable (a get was nil and a set was lost under the default flags).
  - `&:floor`, `&:ceil`, `&:itself`, an aliased `ceil`, and `floor`, `ceil` and `truncate` sent by a run-time name.
  - A method that `define_method` makes under a computed name is found by a plain call, and by a computed `send` (which was a
    NotImplementedError), when the program has no `def` of that name.
  - A lambda with keyword parameters checks its positional count (`wrong number of arguments (given 0, expected 1..2;
    required keyword: k)`), and keeps its keywords as a `define_method` body.
  - A blockless `each`, `each_with_index` or `map` that is returned, passed as an argument or stored is an Enumerator, not an
    Array; `Enumerator#inspect` is `#<Enumerator: [1, 2]:each>`, and its `each_with_index` with a block gives the receiver.
