- `nfcxxIncremental`: incremental builds inside Nix. A package of `nfcxxStdenv` gets a derivation for each group of its compiles, and a change
  compiles only the groups that read a changed file (`docs/notes/nix-incremental.md`). Needs `ca-derivations`.
