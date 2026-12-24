# zstd build

`scripts/setup-zstd.rb` builds zstd 1.5.7 (compression and decompression) with `nfcc` into `build/zstd/<backend>/libzstd.a`, with
`zstd.h`, `zstd_errors.h`, zstd's BSD `LICENSE` and a `MANIFEST` beside it. The default backend is pathb; `NFCXX_BACKEND=gcc` or
`qbe` picks another. The release tarball is checked against a SHA-256 pin before use and kept in `build/zstd`. The build has no
assembly (`ZSTD_DISABLE_ASM`), no threads and no formats older than zstd 0.8.

`nfcxx nix` (`nix.md`) links the gcc build; `tests/nix/run.sh` decompresses a tarball with it. The pathb and qbe builds have not been
tried yet.
