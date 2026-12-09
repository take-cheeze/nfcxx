- Haskell inputs: `scripts/setup-microhs.sh` now installs MicroHs with its `make install` (base with `bytestring`, `text`,
  `stm`, ...) and pinned Hackage packages (`containers`, `transformers`, `mtl`) through `mcabal`; more with
  `scripts/setup-microhs.sh NAME-VERSION`. `nfcxx` takes `.hs`/`.lhs` inputs too, so Haskell and C++ build in one command.
  The `.hs` file's directory is on the include path, for FFI headers. See `docs/notes/haskell.md`.
