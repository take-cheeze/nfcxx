- Path B borrow checker: the CI check that the native checker answers as CRuby does now also covers the options the driver uses
  (`--assume-calls`, `--lenient-init`, `--heap-use`, `--per-function`), several processes (`--jobs`) and kept results (`--cache`,
  whose files must be the same too). A script world's case may name `{scratch}`, a directory of its own for each side, and is then
  run twice. `docs/notes/pathb-borrowck.md` says how to run the check locally.
