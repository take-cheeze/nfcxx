#!/usr/bin/env bash
# Build mold 3 (the Rust linker, https://github.com/rui314/mold) into build/mold/bin: mold and ld.mold, so that
#   PATH="$PWD/build/mold/bin:$PATH" NFCXX_LD=mold ./nfcxx ...
# links with it. The source is the v3.0.0 tag, checked against the pinned commit below; the build is cargo's
# (Rust 1.95 or newer, and network access for its crates, including the mimalloc_rust git dependency).
exec "$(dirname "$0")/setup-mold.rb" "$@"
