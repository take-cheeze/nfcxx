#!/usr/bin/env bash
# Build Shokado (3rd/shokado, https://github.com/shokado/shokado: a GPU compiler library and the Bento shading language) into
# build/shokado: bin/bto-c (Bento to Shokado IR), bin/skd-llc (IR to SPIR-V, DXIL, AIR or GLSL), bin/skd-val, and std.sbc
# (Bento's standard module). The SYCL path over Shokado uses them (docs/notes/sycl-shokado.md): scripts/sycl-build.rb
# --backend=shokado at build time and lib/sycl/include/sycl/rt_shokado.hpp at run time.
# Needs a C11 compiler, make and python3. The build happens in a copy of the source so the submodule stays clean.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu)
git -C "$root" submodule update --init --depth 1 3rd/shokado

src=$root/build/shokado-src
out=$root/build/shokado
rm -rf "$src" "$out"
mkdir -p "$root/build" "$out/bin"
cp -r "$root/3rd/shokado" "$src"
rm -rf "$src/.git" "$src/.build"
make -C "$src" -j"$jobs" RELEASE=1 >/dev/null
for t in bto-c skd-llc skd-val skd-dis; do cp "$src/.build/release/bin/$t" "$out/bin/"; done
cp "$src/.build/release/std.sbc" "$out/"
echo "built: $out/bin/bto-c, $out/bin/skd-llc ($(cat "$src/VERSION"))"
