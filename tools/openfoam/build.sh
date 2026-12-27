#!/usr/bin/env bash
# Build OpenFOAM's core library (libOpenFOAM) with nfcxx on Path B (docs/notes/openfoam.md).
#   tools/openfoam/build.sh [OPENFOAM_DIR]   (default: build/openfoam; fetched when it is not there)
# Needs: flex, libfl-dev, zlib1g-dev, make, g++ (for wmake's own tools) and a built Path B (scripts/setup-pathb.sh).
# JOBS sets the number of compiles at a time (default 4).
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
of=${1:-$root/build/openfoam}
rev=48d196c29aabdc989c23834c09a55e83f632d7f5 # v2612
if [ ! -d "$of/wmake" ]; then
  git init -q "$of"
  git -C "$of" fetch -q --depth 1 https://gitlab.com/openfoam/core/openfoam.git "$rev"
  git -C "$of" checkout -q FETCH_HEAD
fi
of=$(cd "$of" && pwd)
# A wmake compiler "Nfcxx": Gcc's rules with nfcxx as the compiler and linker.
rules=$of/wmake/rules/linux64Nfcxx
rm -rf "$rules"
cp -r "$of/wmake/rules/linux64Gcc" "$rules"
sed -i "s#^include \$(GENERAL_RULES)/Gcc/link-c++#CC := $root/nfcxx --backend=pathb -std=c++17\n&#" "$rules/c++"
cd "$of"
set +eu # OpenFOAM's bashrc is not written for them
source etc/bashrc WM_COMPILER=Nfcxx WM_MPLIB=dummy >/dev/null 2>&1
set -eu
export WM_NCOMPPROCS=${JOBS:-4}
make -s -C wmake/src CC=g++
wmakeLnIncludeAll -silent src >/dev/null
wmake libo src/OSspecific/POSIX
wmake src/Pstream/dummy
wmake src/OpenFOAM
ls -l "$FOAM_LIBBIN/libOpenFOAM.so"
echo "environment: cd $of && source etc/bashrc WM_COMPILER=Nfcxx WM_MPLIB=dummy"
