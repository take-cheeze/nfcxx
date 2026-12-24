- `-fborrowck` no longer reports these valid C++ programs: a local set on only some paths to a read (`-fborrowck-init` reports it as
  before), a jump past a declaration into its scope, a temporary bound to a local reference, a caught pointer that is returned, a
  program's own `operator new`, and atomics that return void.
- `-fborrowck` checks every Path B compile. A build of several sources, one with an `NFCXX_` variable that the driver's plan does not
  read, `--backend=pathb` and `--freestanding` could be built unchecked without a word.
