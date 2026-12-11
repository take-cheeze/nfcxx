# A compiler given as a cache entry before project() (as a toolchain file or -D does) is kept: project(C) does not replace
# it. Its file name is printed as a warning; expected.txt is what CMake prints.
cmake_minimum_required(VERSION 3.16)
set(CMAKE_C_COMPILER gcc CACHE FILEPATH "a compiler set before project(), as a toolchain file does")
project(cc C)
get_filename_component(CC_NAME "${CMAKE_C_COMPILER}" NAME)
message(WARNING "CC=[${CC_NAME}]")
