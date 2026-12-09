#!/usr/bin/env bash
# Fetches the CUDA runtime and CCCL from PyPI (the nvidia-cuda-runtime and nvidia-cuda-cccl wheels) and assembles a
# CUDA_HOME-shaped directory (include/, lib64/) that nfcxx uses in place of the toolkit's, so the build needs no
# toolkit libraries. Usage: scripts/fetch-cudart-wheel.sh [MAJOR.MINOR]
#   Prints "cuda-home: DIR"; use it as NFCXX_CUDA_WHEEL (or CUDA_HOME). Default MAJOR.MINOR is the toolkit's in CUDA_HOME.
#   For each package the release with that MAJOR.MINOR is picked, else the newest of the same major. sha256 is checked
#   against PyPI's JSON before anything is unpacked.
exec "$(dirname "$0")/fetch-cudart-wheel.rb" "$@"
