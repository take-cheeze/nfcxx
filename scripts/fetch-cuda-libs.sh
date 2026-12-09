#!/usr/bin/env bash
# Fetches the CUDA libraries that the library-link tests need from PyPI (NVIDIA's wheels) and assembles a
# CUDA_HOME-shaped directory: include/ (cuda_runtime.h, the crt/ headers, cccl/ under include/cccl, cublas_v2.h,
# cudnn.h), lib64/ (libcudart, libcublas, libcudnn, with unversioned names) and bin/ptxas. Nothing is run on a GPU:
# the directory is for compiling and linking. Usage: scripts/fetch-cuda-libs.sh [DIR]   (default: $CUDA_LIBS_DIR or
# ~/.cache/nfcxx/cuda-libs). Prints "cuda-home: DIR"; use it as CUDA_HOME.
# Wheel versions are pinned, so the directory is the same from run to run. Each wheel is a zip; the files are
# copied out of it and the libraries get the unversioned symlinks that -lcublas, -lcudnn and -lcudart need.
exec "$(dirname "$0")/fetch-cuda-libs.rb" "$@"
