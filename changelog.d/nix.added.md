- `nfcxx nix`: a user-space Nix for flakes (`tools/nix`, `build/nfcnix`): `build`, `run`, `shell`, `develop`, `eval`, `flake ...`, `store gc` without
  root, daemon or a `/nix` on the host. An evaluator, flake inputs and lock files, a client of binary caches and a sandboxed builder
  over a private store that is bound at `/nix/store` in a namespace; hashes, lock files and the store's format are stock Nix's
  (`tests/nix/run.sh`, `docs/notes/nix.md`).
