- `nfcxx nix --store URI` with another machine, the host's Nix daemon (`daemon`, `unix://SOCKET`) or a binary cache, for `build`, `path-info`, `log` and
  the `store` commands; `copy --from daemon`. New: `config show`, `config check`, `nar`, `realisation info`, `store copy-log`, `store copy-sigs`.
- `nfcxx nix` follows more settings: `timeout`, `max-silent-time`, `max-build-log-size`, `log-lines`, `secret-key-files`, `post-build-hook`,
  `keep-outputs`, `keep-derivations`, `tarball-ttl`, `connect-timeout`, `download-attempts`, `bash-prompt*`, `commit-lock-file-summary`.
