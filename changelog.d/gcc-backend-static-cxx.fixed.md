- `nfcxx --backend=gcc -static` links C++ sources (it failed with `eccp: unknown option: -static`). The link takes a copy of
  `libstdc++.a` with the symbols that EDG's runtime and the EH shim also define made weak (`scripts/static-libs.rb`), so a
  program's own duplicate definitions are still an error.
