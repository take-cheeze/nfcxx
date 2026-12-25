- `nfcxx nix`: a store can be used by stock Nix or its daemon at the same time. Paths are locked as Nix does it, and `store gc` keeps what
  running Nix processes use; before, both building one path made the daemon fail, and so did our `store gc` during its builds.
