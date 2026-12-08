# fpx_detector: an NVBit tool. Built against an NVBit release (NVBit 1.8.2 tested):
#   cmake -S tools/fpx-static/detector -B build/fpx/detector -DNVBIT_ROOT=.../nvbit_release_x86_64 \
#         -DCMAKE_CUDA_ARCHITECTURES=120 && cmake --build build/fpx/detector
# tools/fpx-static/detector/build.sh does both, fetching NVBit if needed.
cmake_minimum_required(VERSION 3.29)
project(fpx_detector LANGUAGES CXX CUDA)
find_package(CUDAToolkit REQUIRED)
set(NVBIT_ROOT "" CACHE PATH "NVBit release directory (contains core/ and tools/)")
if(NOT EXISTS "${NVBIT_ROOT}/tools/cmake/NVBitTool.cmake")
  message(FATAL_ERROR "NVBIT_ROOT=${NVBIT_ROOT} is not an NVBit release")
endif()
include("${NVBIT_ROOT}/tools/cmake/NVBitTool.cmake")

add_nvbit_tool(fpx_detector SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/fpx_detector.cu")
nvbit_add_tool_kernel(fpx_detector
  SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/tool_func/flush_channel.cu"
  MAIN_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/fpx_detector.cu"
  BIN2C_NAME flush_channel_bin
  INCLUDE_DIRS "${NVBIT_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/common.h"
)
