- `scripts/setup-zstd.rb`: zstd 1.5.7 built with `nfcc` into `build/zstd/<backend>` (`docs/notes/zstd.md`). `nfcxx nix` links it and the
  SQLite bundle, and needs neither library on the host.
