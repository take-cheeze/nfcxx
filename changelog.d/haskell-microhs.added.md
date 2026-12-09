- nfcc: Haskell inputs (experimental). `nfcc Main.hs -o prog` translates the program with MicroHs
  (`scripts/setup-microhs.sh`, pinned v0.17.8.0, built from its own C with no GHC) and compiles the C and MicroHs's
  runtime on Path B or the gcc backend. Options: `-Xmhs OPT` and `--hs-runtime`. See `docs/notes/haskell.md` and
  `tests/hs/run.sh`.
