# The derivation and output paths of drv.nix: compared with drv.expected, which stock Nix 2.34.6 wrote
# (nix eval --impure --json -f tests/nix/paths.nix).
builtins.mapAttrs (n: d: map builtins.unsafeDiscardStringContext ([ d.drvPath ] ++ map (o: d.${o}.outPath) (d.outputs or [ "out" ]))) (import ./drv.nix)
