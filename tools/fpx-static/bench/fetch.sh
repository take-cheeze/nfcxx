#!/usr/bin/env bash
# Fetch the benchmark sources of the paper's Table III into build/fpx/bench (shallow clones):
# PolyBench-ACC (PolyBenchGPU), Rodinia (GPU-Rodinia, yuhc's mirror), Parboil (yuhc's
# mirror) and the ISPASS 2009 set (GPGPU-Sim's LPS). Input data sets are not fetched:
# PolyBench, LPS and backprop make their own; see docs/notes/fpx-static.md for the others.
set -eu
root=$(cd "$(dirname "$0")/../../.." && pwd)
dst=${1:-$root/build/fpx/bench}
mkdir -p "$dst"
clone() { [ -d "$dst/$2" ] || git clone -q --depth 1 "https://github.com/$1.git" "$dst/$2"; echo "$dst/$2"; }
clone cavazos-lab/PolyBench-ACC PolyBench-ACC
clone yuhc/gpu-rodinia gpu-rodinia
clone yuhc/gpu-parboil gpu-parboil
clone gpgpu-sim/ispass2009-benchmarks ispass2009-benchmarks
