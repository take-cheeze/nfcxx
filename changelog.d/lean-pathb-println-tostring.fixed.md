- Lean frontend: `IO.println`, `IO.eprintln` and `IO.print` apply the message's `ToString` instance. The instance
  was dropped and the runtime printed the value by its shape, so a `Bool` came out as `1`/`0`, `()` as `0`, a
  constructor as its tag number (`blue` as `2`, `some 499` as `(1 499)`, `none` as `0`), and `IO.eprintln` of a
  value that was not a String wrote to stdout. The runtime now takes Strings only and refuses anything else.
  `ToString (Option α)` is compiled like any other instance, the String and Char instances exist as function values,
  and an instance whose lifted body a specialization refers to is compiled. `tests/lean-pathb/diff/run.sh` runs a
  program with Lean itself and through the route and compares the output. The entries of the proved libraries
  (`lean/*Main.lean`) print Strings only and were not affected.
