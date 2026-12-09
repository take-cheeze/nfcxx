#!/usr/bin/env bash
# Build MicroHs (Lennart Augustsson's Haskell compiler, Apache 2.0, https://github.com/augustss/MicroHs) for nfcc's .hs inputs
# (experimental: docs/notes/haskell.md). MicroHs translates a Haskell program to C (combinator code plus a small table); nfcc then
# compiles that C and MicroHs's C runtime (src/runtime/eval.c, main.c) through its own pipeline.
#
# The source is a shallow clone of the pinned tag (v0.17.8.0) in build/microhs-src; MICROHS_SRC names a checkout to use instead
# (no clone), MICROHS_REPO another remote. The pin is not a submodule: a fresh checkout and CI do not fetch it unless asked.
# The compiler, mcabal and cpphs are built by the host C compiler (CC, default cc) from MicroHs's own generated C, so no GHC is
# needed, and installed by MicroHs's `make install` into build/microhs/home/.mcabal (HOME points there for the install and for
# mcabal: nothing is written to the real home). Then the packages of MICROHS_PACKAGES (default: below, pinned) are fetched from
# Hackage into build/microhs/pkgsrc and installed with mcabal, in order (a package's dependencies first: mcabal's resolver needs
# Stackage, which is not used). Results:
#   build/microhs/home/.mcabal/bin/mhs        the translator the driver runs
#   build/microhs/home/.mcabal/mhs-VERSION    the package directory: base (with bytestring, text, deepseq, directory, stm, ...)
#                                             and the packages above, precompiled
# The runtime objects are built by the driver on first use, per backend (build/microhs/rts/BACKEND/libmhsrts.a).
#   scripts/setup-microhs.sh                   build, install, then the packages
#   scripts/setup-microhs.sh NAME-VERSION...   install more Hackage packages into the same directory (after a build)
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

export HOME=$out/home # MicroHs's install and mcabal write under $HOME/.mcabal
prefix=$HOME/.mcabal
pkgs=${MICROHS_PACKAGES:-ghc-compat-0.5.11.0 array-mhs-0.5.8.1 containers-0.8.1 transformers-0.6.3.0 mtl-2.3.2 cpu-0.1.2}
if [ $# -gt 0 ]; then
  pkgs="$*"
  [ -x "$prefix/bin/mhs" ] || { echo "setup-microhs: MicroHs is not installed; run scripts/setup-microhs.sh first" >&2; exit 1; }
else
  mkdir -p "$HOME"
  make -C "$src" -s CC="${CC:-cc}" CCWARNS=-w install >/dev/null
  rm -rf "$out/rts" # runtime objects of an older build
fi
export PATH=$prefix/bin:$PATH
mkdir -p "$out/pkgsrc"
for p in $pkgs; do
  if [ ! -f "$out/pkgsrc/$p/$p.cabal" ] && [ ! -f "$out/pkgsrc/$p/${p%-*}.cabal" ]; then
    rm -rf "$out/pkgsrc/$p"
    curl -sSfL "https://hackage.haskell.org/package/$p/$p.tar.gz" | tar xz -C "$out/pkgsrc"
  fi
  (cd "$out/pkgsrc/$p" && mcabal -q install) || { echo "setup-microhs: mcabal install $p failed" >&2; exit 1; }
done
ver=$("$prefix/bin/mhs" --numeric-version)
echo "setup-microhs: installed MicroHs $ver in $prefix; packages: $(ls "$prefix/mhs-$ver/packages" | sed -n 's/\.pkg$//p' | tr '\n' ' ')"
