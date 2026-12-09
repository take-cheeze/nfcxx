#!/usr/bin/env bash
# Install TinyGo (https://tinygo.org, a Go compiler built on LLVM) into build/tinygo, for the wasm explorer's Go language
# (docs/notes/wasm-explorer.md): `tinygo build -o prog.ll` writes the LLVM IR that scripts/llvm-to-pathb.rb translates.
# The release is the pinned linux-amd64 tarball, checked against its SHA-256. TinyGo runs the Go toolchain (go, 1.22 to
# 1.25 for this release), which must be on PATH. Does nothing if the pinned version is installed already.
#   FORCE=1   download again
# Exit status: 0 installed (or up to date); 3 cannot be installed here (not linux-amd64, or no download); 1 failed.
exec "$(dirname "$0")/setup-tinygo.rb" "$@"
