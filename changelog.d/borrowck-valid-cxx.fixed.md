- `-fborrowck` no longer reports these valid C++ programs: a local set on only some paths to a read (`-fborrowck-init` reports it as
  before), a jump past a declaration into its scope, a temporary bound to a local reference or to
  a reference member of an aggregate, a GNU compound literal, a class value of a statement expression, a union that a call returns, a caught pointer that is returned, a
  program's own `operator new`, and atomics that return void.
- `-fborrowck` checks every Path B compile. A build of several sources, one with an `NFCXX_` variable that the driver's plan does not
  read, `--backend=pathb` and `--freestanding` could be built unchecked without a word.
- `-fborrowck` checks functions marked `noinline`, `used` or `section`, and ones with fences, which it refused.
