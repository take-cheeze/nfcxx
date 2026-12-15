#!/usr/bin/env bash
# Build the pinned mrustc and Rust 1.90.0 standard library in build/mrustc/src.
# Rebuild when the pinned source tree changes. MRUSTC_REPO overrides the fork URL.
#   FORCE=1        rebuild the compiler and the library
#   PARLEVEL=<n>   parallel jobs (default: the number of CPUs)
# Needs the mrustc build dependencies: a C++14 compiler, GNU make, patch, curl, pkg-config and libz (see its README).
exec "$(dirname "$0")/setup-mrustc.rb" "$@"
