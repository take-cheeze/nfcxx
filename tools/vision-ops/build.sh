#!/bin/sh
# Builds the kernels of ops.cpp: build.sh OUT.so, with ORT_INCLUDE=DIR, the directory of onnxruntime_cxx_api.h (the
# include directory of an ONNX Runtime release no newer than the one that loads the library). Needs OpenCV's headers
# (apt: libopencv-imgproc-dev); OPENCV_INCLUDE names their directory.
#
# ONNX Runtime unloads the library with the last session, and with it OpenCV, whose threads are still there: nodelete.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
exec "${CXX:-c++}" -std=c++17 -O2 -shared -fPIC -fvisibility=hidden -Wall -I"${ORT_INCLUDE:?}" \
  -isystem "${OPENCV_INCLUDE:-/usr/include/opencv4}" -o "${1:?usage: build.sh OUT.so}" "$here/ops.cpp" \
  -Wl,-z,nodelete -lopencv_imgproc -lopencv_core
