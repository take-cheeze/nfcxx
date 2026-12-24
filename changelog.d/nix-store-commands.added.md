- `nfcxx nix`: `search`, `why-depends`, `copy` (binary caches in a directory, other local stores), `key`, and `store` `verify`, `delete`, `repair`,
  `optimise`, `sign`, `ls`, `cat`, `dump-path`, `diff-closures`, `path-from-hash-part`, `info` and `gc --max`; `path-info --sigs` and `-h`, `--stdin`,
  `--arg-from-file`, `--arg-from-stdin`, `--pretty`, `eval --write-to` and `--read-only`, `profile remove|upgrade --regex`
  (`docs/notes/nix.md`, "The store's commands"). `builtins.unsafeGetAttrPos` no longer reads the file from its start each time.
