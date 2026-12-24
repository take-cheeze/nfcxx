- `nfcxx nix`: folders that a build made read-only are 0555 in the store, as in Nix, no longer 0700. Outputs built before keep their modes;
  hashes do not change.
