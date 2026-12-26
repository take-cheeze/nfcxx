#!/usr/bin/env bash
# Build mrustc (thepowersgang/mrustc, the commit pinned below) and its Rust 1.90.0 standard library into
# build/mrustc/src, for scripts/mrustc-nfcc.sh. The first run downloads the rustc 1.90.0 source (about 270 MB) and
# takes a few minutes on 4 cores. Does nothing if the library is built already.
#   FORCE=1        rebuild the compiler and the library
#   PARLEVEL=<n>   parallel jobs (default: the number of CPUs)
# Needs the mrustc build dependencies: a C++14 compiler, GNU make, patch, curl, pkg-config and libz (see its README).
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD; work=$root/build/mrustc; src=$work/src
url=${MRUSTC_REPO:-https://github.com/take-cheeze/mrustc}
tree=57fbb72cf5830e62fbead147788f78fbbd691ab0
jobs=${PARLEVEL:-$(nproc 2>/dev/null || sysctl -n hw.ncpu)}

if [ "${FORCE:-}" != 1 ] && [ "$(cat "$work/built-tree" 2>/dev/null)" = "$tree" ] && [ -x "$src/bin/mrustc" ] && [ -f "$src/output-1.90.0/libstd.rlib.o" ]; then
  exit 0
fi
if [ ! -e "$src/.git" ]; then
  mkdir -p "$work"
  rm -rf "$src"
  git clone --quiet "$url" "$src"
fi
ruby scripts/mrustc-source.rb "$src" "$url" "$tree"
rm -f "$work/built-tree"

# The steps of mrustc's build-1.90.0.sh: the compiler, the rustc source, then the libraries (core, alloc, std, ...).
export RUSTC_VERSION=1.90.0 MRUSTC_TARGET_VER=1.90 OUTDIR_SUF=-1.90.0 MINICARGO_DEFER_CODEGEN=1 PARLEVEL=$jobs
make -C "$src" -j"$jobs"
make -C "$src" RUSTCSRC
make -C "$src" -f minicargo.mk LIBS
echo "$tree" > "$work/built-tree"
echo "setup-mrustc: $src/bin/mrustc and $src/output-1.90.0 built"
