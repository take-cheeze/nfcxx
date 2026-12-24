- Link-time optimization on arm64 macOS (`-flto`, `-flto=thin`, slim objects, `NFCXX_LTO_CACHE`), with Apple's tools only. As with
  Apple's own `-flto`, a program keeps its exported symbols only with `-rdynamic` or an export list (docs/notes/pathb-lto.md,
  "macOS").
