- `scripts/mrbbc-run` runs a script's first run (or any run whose executable is stale) at once in nfcast-rb, the interpreter
  of mrbbc's IR, while the native build goes on in a detached process; the next run is native. It does so in `auto` (the
  default) and `background` when nfcast-rb's host is built (`ruby scripts/nfcast-rb-build.rb`) and up to date, and the host
  takes the IR (`nfcast-rb --check`); otherwise they behave as before. `MRBBC_RUN=interp` always interprets, building the
  host when it is missing or stale. The interpreter runs the IR the native build is made from, which the build now keeps
  in the cache entry (`program.ir`).
- `$0` of a script run by `scripts/mrbbc-run` is the script as the command line names it, as with CRuby, natively and
  interpreted (`nfcast-rb --progname=NAME`); it was the cached executable's path.
- `scripts/nfcast-rb-build.rb` writes a stamp of the host's inputs beside it.
- See `docs/notes/mrbbc-run.md`. The tests are in `tests/mrbbc-run/run.rb`.
