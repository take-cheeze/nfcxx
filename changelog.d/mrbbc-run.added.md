- `scripts/mrbbc-run SCRIPT [ARGS...]` runs a Ruby script as a native executable. mrbbc compiles it on its first run, and a
  per-user cache (`MRBBC_RUN_CACHE`, default `~/.cache/nfcxx-mrbbc-run`) keeps the executable. Later runs of an unchanged script
  exec it from the bash launcher, with no Ruby process: about 15 ms on a small script, against about 75 ms for CRuby.
- Each entry carries the same stamp as the driver's compiled helpers. Editing the script or any compiler input rebuilds it, and
  a touch alone does not.
- A script mrbbc refuses runs under CRuby, and the refusal is remembered. That includes a script that evaluates a String, which
  is checked before the build.
- `MRBBC_RUN=background` runs CRuby now and builds for the next run. `ruby` always runs CRuby. `mrbbc` requires the compiled
  executable.
- The build-and-stamp code of `scripts/setup-mrbbc-scripts.rb` moved to `scripts/nfcxx-mrbbc-build.rb`, which both use.
- See `docs/notes/mrbbc-run.md`. The tests are in `tests/mrbbc-run/run.rb`.
