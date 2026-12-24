- `nfcxx nix`: private `github:`, `gitlab:` and `sourcehut:` inputs with `access-tokens`, and `netrc-file` for downloads; `--inputs-from`,
  `--override-flake`, `--no-use-registries`, `--reference-lock-file`, `--output-lock-file`; `registry list|add|remove|pin|resolve`,
  `flake clone` and `flake prefetch-inputs` (`docs/notes/nix.md`, "Registries" and "Private inputs"). The archives of a flake's inputs are
  downloaded at the same time.
