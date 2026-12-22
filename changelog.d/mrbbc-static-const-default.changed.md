- mrbbc: constant slots (`--static-const`) are on by default; `--no-static-const` turns them off (needed with a moving collector).
- mrbbc: with an `--entry-point`, uncalled method bodies are pruned by default (`--no-prune-uncalled` keeps them). A method the host
  calls by name other than an entry point needs `--keep-name`.
