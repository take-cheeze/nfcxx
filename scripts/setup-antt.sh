#!/usr/bin/env bash
# Build AnTT (Anthropic's proof assistant for Cartesian cubical type theory, Apache 2.0, https://github.com/anthropics/rattle,
# directory antt/) for the AnTT side of nfcxx (antt/, docs/notes/antt.md): `antt check` over antt/src, and `antt-core`, the slow
# kernel that rechecks what `antt check` wrote.
#
# The source is the antt/ directory of a shallow, sparse clone of the pinned commit in build/antt-src; ANTT_SRC names a checkout of
# the rattle repository to use instead (no clone), ANTT_REPO another remote. The pin is not a submodule: a fresh checkout and CI
# do not fetch it unless asked. The build needs rustup (it fetches the nightly that antt/rust-toolchain.toml pins, 1.99) and a
# C compiler (mimalloc); it takes about 15 minutes and 9 GiB of memory on a first run. Results:
#   build/antt/bin/antt, build/antt/bin/antt-core   the checker and the slow kernel
#   build/antt/lib                                   AnTT's standard library `std` with its links resolved (cp -rL), which
#                                                    antt/antt-project.json mounts
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
pin=3237c1496bb7566637d2bacf51c67d8c984d4e56
out=$root/build/antt
if [ -n "${ANTT_SRC:-}" ]; then
  src=$ANTT_SRC
else
  src=$root/build/antt-src
  if [ ! -f "$src/antt/Cargo.toml" ]; then
    rm -rf "$src"; mkdir -p "$src"
    git init -q "$src"
    git -C "$src" remote add origin "${ANTT_REPO:-https://github.com/anthropics/rattle}"
    git -C "$src" sparse-checkout set antt
    git -C "$src" fetch -q --depth 1 --filter=blob:none origin "$pin"
    git -C "$src" checkout -q FETCH_HEAD
  fi
fi
[ -f "$src/antt/Cargo.toml" ] || { echo "setup-antt: no antt/Cargo.toml under $src" >&2; exit 1; }
command -v cargo >/dev/null 2>&1 || { echo "setup-antt: cargo (rustup) is not installed" >&2; exit 1; }

(cd "$src/antt" && cargo build --release -p antt -p antt-core)
mkdir -p "$out/bin"
cp "$src/antt/target/release/antt" "$src/antt/target/release/antt-core" "$out/bin/"
rm -rf "$out/lib"
cp -rL "$src/antt/lib" "$out/lib" # files ported from other projects are links into third_party/
echo "setup-antt: $out/bin/antt"
