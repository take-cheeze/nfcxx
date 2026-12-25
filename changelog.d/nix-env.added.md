- `nfcxx nix-env` and `nfcxx nix-channel`, also as links of those names to `build/nfcnix`: packages by their names or attributes, with the profiles,
  generations and channels of stock Nix (`docs/notes/nix.md`, "nix-env and nix-channel"). Channels are also what `<nixpkgs>` means without a
  `NIX_PATH`.
- `nfcxx nix profile`, `develop`, `print-dev-env` and `build` take `--profile PATH`; `nix-collect-garbage -d` covers these profiles. `nix profile
  wipe-history --older-than Nd` keeps the generation that was in use N days ago, as stock Nix does.
