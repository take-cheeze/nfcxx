- `edg-tidy --fix` no longer writes fixes that fail to compile for `misc-const-correctness`,
  `modernize-use-nullptr`, `modernize-return-braced-init-list`, `readability-container-size-empty` and
  `performance-unnecessary-value-param`; a parameter copied once is now moved, as clang-tidy does.
