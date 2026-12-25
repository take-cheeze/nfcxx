- `nfcxx nix`: `build --eval-store DIR`, `copy --from ... --profile`, `store make-content-addressed --from` and `--to`, `store roots-daemon` and the store
  parameter `use-roots-daemon`; copies and transfers in `--log-format internal-json`; the lexer is faster (4% fewer instructions for nixpkgs' `hello`)
