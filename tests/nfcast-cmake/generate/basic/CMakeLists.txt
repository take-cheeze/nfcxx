# Generate build.ninja (driver.cpp) and build it with ninja: a static library, an executable that links it, and a
# custom command whose argument is a generator expression that is empty in this configuration (cmake drops it).
cmake_minimum_required(VERSION 3.20)
project(GenBasic CXX)
set(CMAKE_CXX_STANDARD 17)
set(debug_opts "$<$<CONFIG:Debug>:-DDEBUG_BUILD>")
add_library(greet STATIC src/greet.cpp)
target_include_directories(greet PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(greet PUBLIC GREET_NAME="generated")
add_executable(app app/main.cpp)
target_link_libraries(app PRIVATE greet)
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/gen.txt
  COMMAND ${CMAKE_COMMAND} -E echo generated ${debug_opts} > ${CMAKE_CURRENT_BINARY_DIR}/gen.txt
  VERBATIM)
add_custom_target(gen ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/gen.txt)
