#!/usr/bin/env bash
# Builds pco_cs (pco_cs.c) inside a Mesa 26.2 release tree, the way yakogl's tools/pco_shc builds its
# harness: extract the tarball, copy the harness next to Mesa's Vulkan driver, add it to that directory's
# meson.build, configure only the PowerVR Vulkan driver, and build the one executable.
#
# Usage: tools/pvr-probe/pco-cs/build.sh <mesa-26.2.x.tar.xz> [<work dir>]
# The tree goes to <work dir>/mesa-<version> (default work dir: build/pco-cs at the repository root),
# deleted and recreated first. Prints where pco_cs is.
#
# Needs: meson >= 1.4, ninja, python3 mako/yaml/packaging, clang + LLVM >= 18 with their dev packages,
# SPIRV-LLVM-Translator (libLLVMSPIRVLib), SPIRV-Tools and SPIRV-Headers, libdrm, expat, zlib, zstd,
# bison, flex. On Ubuntu 24.04:
#   apt-get install meson ninja-build python3-mako python3-yaml python3-packaging llvm-18-dev
#     libclang-18-dev libclang-cpp18-dev llvm-spirv-18 libllvmspirvlib-18-dev spirv-tools
#     spirv-headers libdrm-dev libexpat1-dev zlib1g-dev libzstd-dev bison flex
# and meson from pip (24.04's 1.3.2 is too old). Tried with the Mesa 26.2.4 tarball of Ubuntu 26.04
# (archive.ubuntu.com, pool/main/m/mesa/mesa_26.2.4.orig.tar.xz).
#
# Without sudo, nix can supply the dependencies instead. Mesa's own clang/LLVM tools are the fragile part (a
# system llvm-config next to nix's libLLVM fails at run time), so take mesa_clc and pco_clc prebuilt from
# nixpkgs' mesa and build without LLVM. The tools must be the tarball's version: they write serialized NIR
# into the build, and 26.2.4 can't read 26.3.1's (pco_cs then fails an assertion in nir_serialize.c).
# Checked with Mesa 26.3.1 (archive.mesa3d.org/mesa-26.3.1.tar.xz) and nixpkgs' mesa 26.3.1:
#   T=$(nix build --no-link --print-out-paths nixpkgs#mesa.cross_tools)
#   nix develop nixpkgs#mesa --command env PATH="$T/bin:$PATH" PCO_CS_LLVM=disabled \
#     MESON_EXTRA="-Dmesa-clc=system -Dprecomp-compiler=system" tools/pvr-probe/pco-cs/build.sh mesa-26.3.1.tar.xz
# (drop pyenv shims from PATH first if you use pyenv: meson finds their python3.x and fails.)
set -euo pipefail

[ $# -ge 1 ] && [ $# -le 2 ] || { sed -n '5,7p' "$0" >&2; exit 2; }
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
TARBALL="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
WORK="${2:-$ROOT/build/pco-cs}"
mkdir -p "$WORK"
WORK="$(cd "$WORK" && pwd)"

NAME=$(tar -tf "$TARBALL" | sed -n 1p | cut -d/ -f1)
case "$NAME" in
  mesa-26.2.*|mesa-26.3.*) ;;
  *) echo "expected a mesa-26.2.x or 26.3.x tarball, got $NAME" >&2; exit 1 ;;
esac
SRC="$WORK/$NAME"
rm -rf "$SRC"
tar -C "$WORK" -xf "$TARBALL"
cp "$HERE/pco_cs.c" "$SRC/src/imagination/vulkan/"
cat "$HERE/meson-pco-cs.snippet" >> "$SRC/src/imagination/vulkan/meson.build"

cd "$SRC"
meson setup build \
  -Dbuildtype=debugoptimized -Dvulkan-drivers=imagination -Dgallium-drivers= \
  -Dgles1=disabled -Dgles2=disabled -Dglx=disabled -Degl=disabled -Dplatforms= \
  -Dllvm="${PCO_CS_LLVM:-enabled}" ${MESON_EXTRA:-}
ninja -C build src/imagination/vulkan/pco_cs
echo "PCO_CS=$SRC/build/src/imagination/vulkan/pco_cs"
