#!/usr/bin/env bash
# Build mrustc (thepowersgang/mrustc, the commit pinned below) and its Rust 1.90.0 standard library into
# build/mrustc/src, for scripts/mrustc-nfcc.sh. The first run downloads the rustc 1.90.0 source (about 270 MB) and
# takes a few minutes on 4 cores. Does nothing if the library is built already.
#   FORCE=1        rebuild the compiler and the library
#   PARLEVEL=<n>   parallel jobs (default: the number of CPUs)
# Needs the mrustc build dependencies: a C++14 compiler, GNU make, patch, curl, pkg-config and libz (see its README).
exec "$(dirname "$0")/setup-mrustc.rb" "$@"
