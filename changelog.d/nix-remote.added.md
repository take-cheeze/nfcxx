- `nfcxx nix`: other machines and buckets. `copy` and `substituters` take `ssh://` and `ssh-ng://` stores and `s3://` binary caches, `copy --to` also
  `https://`, and `copy` can go from one store to another (`--from` with `--to`). Remote builders: `builders`, `--builders`, `/etc/nix/machines`,
  `builders-use-substitutes`, and `max-jobs = 0`. `nix-store --serve [--write]` is the other side for a stock Nix or another nfcxx
  (`docs/notes/nix.md`, "Other machines").
