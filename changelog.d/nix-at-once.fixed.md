- `nfcxx nix`: commands that run at the same time no longer fail or read half a file while one writes `flake.lock`, and only one of them
  builds the tool when it is missing or old.
