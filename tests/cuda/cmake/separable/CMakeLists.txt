# Device code across files, by CMake's own rules: -rdc=true compiles, a separate device link (-dlink) that takes a static
# library, and a host link by the C++ compiler. The sources are those of tests/cuda/lto.
cmake_minimum_required(VERSION 3.24)
project(separable LANGUAGES CXX CUDA)
set(src ${CMAKE_CURRENT_SOURCE_DIR}/../../lto)
add_library(dev STATIC ${src}/share_lib.cu)
set_target_properties(dev PROPERTIES CUDA_SEPARABLE_COMPILATION ON)
add_executable(share ${src}/share_main.cu)
set_target_properties(share PROPERTIES CUDA_SEPARABLE_COMPILATION ON CUDA_RUNTIME_LIBRARY Shared)
target_link_libraries(share dev)
