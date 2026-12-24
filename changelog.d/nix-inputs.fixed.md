- `nfcxx nix`: as in stock Nix, names in a `flake.nix` are not looked up in the user's and the system's registry, `flake lock --override-input`
  writes the lock file, which keeps the reference of the `flake.nix`, and a plain URL of a flake is a tarball's whatever its ending. A folder
  that contains the store is refused instead of being copied into itself until its names are too long.
