- nfld (the linker in Ruby) takes `--gc-sections`, version scripts, `--dynamic-list`, `--exclude-libs`, `--wrap`, `--defsym`, `--build-id`,
  `--hash-style`, `-Map`, `--unresolved-symbols`, `-z muldefs`, TLS descriptors, zlib-compressed debug sections and thin archives; Rust
  programs and cdylibs and Go programs with cgo link with it (docs/notes/nfld.md).
