#!/usr/bin/env bash
# Fetches cosmocc (the Cosmopolitan Libc C/C++ toolchain, https://github.com/jart/cosmopolitan) into build/cosmocc, for
# `nfcxx --cosmo` (docs/notes/cosmo.md). Nothing is built from source: the release zip is unpacked as it is.
#   COSMOCC_URL=URL       the zip (default: the 4.0.2 release asset on GitHub; cosmo.zip is not reachable from CI)
#   COSMOCC_SHA256=HEX    checked against the zip (default: the 4.0.2 asset's digest)
#   COSMOCC_DIR=DIR       where it goes (default: build/cosmocc)
exec "$(dirname "$0")/setup-cosmo.rb" "$@"
