- `nfcxx nix`: `profile`, `develop`, flake references, fetching and lock files are Ruby programs now (`scripts/nfcxx-nix-helper.rb`),
  compiled by mrbbc when their native build is fresh and run by Ruby otherwise (`docs/notes/nix.md`).
- `nfcxx nix flake lock`: a lock file with an input that has relative path inputs of its own can be used again (it was an error);
  `flake update` takes the locks below an input from that input's `flake.lock`, as stock Nix does.
