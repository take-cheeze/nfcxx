#!/usr/bin/env bash
# Build MicroHs (Lennart Augustsson's Haskell compiler, Apache 2.0, https://github.com/augustss/MicroHs) for nfcc's .hs inputs
# (experimental: docs/notes/haskell.md). MicroHs translates a Haskell program to C (combinator code plus a small table); nfcc then
# compiles that C and MicroHs's C runtime (src/runtime/eval.c, main.c) through its own pipeline.
#
# The source is a shallow clone of the pinned tag (v0.17.8.0) in build/microhs-src; MICROHS_SRC names a checkout to use instead
# (no clone), MICROHS_REPO another remote. The pin is not a submodule: a fresh checkout and CI do not fetch it unless asked.
# The compiler itself (bin/mhs) is built by the host C compiler (CC, default cc) from MicroHs's own generated/mhs.c, so no GHC is
# needed. Results:
#   build/microhs-src/bin/mhs   the translator (it finds its library next to itself, in build/microhs-src/lib)
#   build/microhs/mhscache      MicroHs's compilation cache of its whole library (read-only for the driver: 0.7 s per program
#                               instead of 14 s)
# The runtime objects are built by the driver on first use, per backend (build/microhs/rts/BACKEND/libmhsrts.a).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
pin=703ae62a270cbd1fd5925ef10f60feb46038478f # v0.17.8.0
src=${MICROHS_SRC:-$root/build/microhs-src}
out=$root/build/microhs

if [ -z "${MICROHS_SRC:-}" ] && [ ! -f "$src/generated/mhs.c" ]; then
  rm -rf "$src"; mkdir -p "$(dirname "$src")"
  git init -q "$src"
  git -C "$src" fetch -q --depth 1 "${MICROHS_REPO:-https://github.com/augustss/MicroHs}" "$pin"
  git -C "$src" checkout -q FETCH_HEAD
fi
[ -f "$src/generated/mhs.c" ] || { echo "setup-microhs: no generated/mhs.c under $src" >&2; exit 1; }

make -C "$src" -s CC="${CC:-cc}" CCWARNS=-w mhs.conf bin/mhs
mkdir -p "$out"
rm -f "$out/mhscache.tmp"
(cd "$src" && bin/mhs -q -CW"$out/mhscache.tmp" AllOfLib)
mv "$out/mhscache.tmp" "$out/mhscache"
rm -rf "$out/rts" # runtime objects of an older build
echo "setup-microhs: built $src/bin/mhs ($("$src/bin/mhs" --numeric-version)) and $out/mhscache"
