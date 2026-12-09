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
# Hackage (or git, see install_pkg) into build/microhs/pkgsrc and installed with mcabal, each with the dependencies mcabal
# reports missing (mcabal's own resolver needs Stackage, which is not used). Results:
#   build/microhs/home/.mcabal/bin/mhs        the translator the driver runs
#   build/microhs/home/.mcabal/mhs-VERSION    the package directory: base (with bytestring, text, deepseq, directory, stm, ...)
#                                             and the packages above, precompiled
# The runtime objects are built by the driver on first use, per backend (build/microhs/rts/BACKEND/libmhsrts.a).
#   scripts/setup-microhs.sh                   build, install, then the packages
#   scripts/setup-microhs.sh PKG...            install more packages into the same directory (after a build): NAME-VERSION,
#                                              NAME, or NAME=git+URL[#BRANCH]; missing dependencies are installed first (see
#                                              install_pkg)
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
ver=$("$prefix/bin/mhs" --numeric-version)
pkgdir=$prefix/mhs-$ver/packages

# the newest normal version of package $1 on Hackage
latest() {
  curl -sSf -H 'Accept: application/json' "https://hackage.haskell.org/package/$1/preferred" |
    ruby -rjson -e 'v = JSON.parse($stdin.read)["normal-version"]; abort "no version" if v.nil? || v.empty?; puts v.first'
}

# git_source NAME: "URL BRANCH DIR" ("-" for none) when MicroHs's own Makefile.packages (at the pin) installs NAME from a git
# repository (a fork for MicroHs, or a head newer than Hackage's release), else nothing
git_source() {
  PKG=$1 ruby -ne 'l = $_.strip.sub(/\A\$\(MINST\)\s*/, ""); next unless l.start_with?("--git")
    puts [l[/--git="?([^ "]+)/, 1], l[/--branch=([^ "]+)/, 1] || "-", l[/--dir=(\S+)/, 1] || "-"].join(" ") if l.split.last == ENV["PKG"]' \
    "$src/Makefile.packages"
}

# install_pkg SPEC DEPTH: fetch a package and mcabal-install it. SPEC is NAME-VERSION (from Hackage), NAME, or
# NAME=git+URL[#BRANCH] (a shallow clone of the repository's head). A bare NAME is skipped when some version of it is installed;
# otherwise it comes from the git repository MicroHs's Makefile.packages names for it, if any, else its newest Hackage version.
# Dependencies are resolved by mcabal's own report: when the install stops at "dependency not installed: DEP" (after mcabal's
# renames, such as array to array-mhs), DEP is installed first, as a bare NAME, and the install is tried again. Version bounds
# are not solved: the version chosen has to fit.
install_pkg() {
  local p=$1 depth=$2 name url=- branch=- sub=- work log dep tries=0
  [ "$depth" -le 20 ] || { echo "setup-microhs: dependencies nested too deep at $p" >&2; return 1; }
  if [[ $p == *=git+* ]]; then
    name=${p%%=*}; url=${p#*=git+}
    if [[ $url == *#* ]]; then branch=${url#*#}; url=${url%%#*}; fi
  elif [[ ! $p =~ -[0-9][0-9.]*$ ]]; then
    name=$p
    if compgen -G "$pkgdir/$name-[0-9]*.pkg" >/dev/null; then return 0; fi
    read -r url branch sub <<<"$(git_source "$name")" || true
    if [ -z "$url" ]; then
      url=-
      p=$name-$(latest "$name") || { echo "setup-microhs: no Hackage package $name" >&2; return 1; }
    fi
  fi
  if [ "${url:--}" != - ]; then
    if compgen -G "$pkgdir/$name-[0-9]*.pkg" >/dev/null; then return 0; fi
    work=$out/pkgsrc/$name-git
    if [ ! -d "$work/.git" ]; then
      rm -rf "$work"
      local opts=(-q --depth 1)
      [ "$branch" != - ] && opts+=("--branch=$branch")
      git clone "${opts[@]}" "$url" "$work"
    fi
    [ "$sub" != - ] && work=$work/$sub
    p="$name (git: $url)"
  else
    [ -f "$pkgdir/$p.pkg" ] && return 0
    work=$out/pkgsrc/$p
    if [ ! -f "$work/${p%-*}.cabal" ]; then
      rm -rf "$work"
      curl -sSfL "https://hackage.haskell.org/package/$p/$p.tar.gz" | tar xz -C "$out/pkgsrc"
    fi
  fi
  while :; do
    if log=$(cd "$work" && mcabal -q install 2>&1); then
      echo "setup-microhs: installed $p"
      return 0
    fi
    dep=$(sed -n 's/.*dependency not installed: \([A-Za-z0-9-]*\).*/\1/p' <<<"$log" | head -1)
    tries=$((tries + 1))
    if [ -z "$dep" ] || [ $tries -gt 30 ]; then
      echo "$log" >&2
      echo "setup-microhs: mcabal install $p failed" >&2
      return 1
    fi
    echo "setup-microhs: $p needs $dep"
    install_pkg "$dep" $((depth + 1)) || return 1
  done
}

for p in $pkgs; do install_pkg "$p" 0 || exit 1; done
echo "setup-microhs: installed MicroHs $ver in $prefix; packages: $(ls "$prefix/mhs-$ver/packages" | sed -n 's/\.pkg$//p' | tr '\n' ' ')"
