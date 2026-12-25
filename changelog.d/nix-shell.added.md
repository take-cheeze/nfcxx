- `nfcxx nix-shell`: `-p PACKAGE...`, `shell.nix` or another file with `-A`, `-E`, `--run`, `--command`, `--pure` and `--keep`, without a `NIX_PATH`
  with the flake registry's nixpkgs (`docs/notes/nix.md`, "nix-shell").
- `nfcxx nix develop`: `--phase NAME`, `--unpack`, `--configure`, `--build`, `--check`, `--install`, `--installcheck` and `--redirect`, the last for
  `print-dev-env` too; `--set-env-var`, `--unset-env-var` and `--keep-env-var` for `develop`, `shell` and `run`, with stock Nix's rules: `--keep`
  without `--ignore-env` is an error now. `nfcxx nix env shell` works.
