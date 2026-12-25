- `nfcxx nix-store` has the rest of its operations (`--export`, `--import`, `--verify`, `--dump-db`, `--add-fixed`, `-q --tree`, `--graph`, `--roots`, ...);
  new are `nix-hash`, `nix-copy-closure`, `nix-instantiate --parse` and `--xml`, `nix-prefetch-url -A` and `mirror://`, the settings `timeout`,
  `max-silent-time` and `max-build-log-size`, and `outputHashMode = "git"` with `git-hashing` (`docs/notes/nix.md`, "The old commands").
