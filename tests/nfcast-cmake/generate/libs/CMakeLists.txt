# shared and object libraries, export symbols and visibility, system and imported include directories, install(TYPE)
cmake_minimum_required(VERSION 3.20)
project(libs CXX)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sys/sys.h" "#define SYS 5\n")

add_library(objs OBJECT obj.cpp)
set_target_properties(objs PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(shared SHARED shared.cpp $<TARGET_OBJECTS:objs>)
set_target_properties(shared PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
target_include_directories(shared SYSTEM PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/sys")
target_compile_options(shared PRIVATE "$<$<STREQUAL:a,a>:-DFROM_GENEX=1;-DALSO=2>")
target_compile_definitions(shared PRIVATE "$<IF:$<VERSION_LESS:1.2,1.10>,NEWER=1,NEWER=0>")

add_executable(app main.cpp)
target_precompile_headers(app PRIVATE <cstdio>)
target_link_libraries(app PRIVATE shared)
add_custom_command(TARGET app POST_BUILD COMMAND app > gen.txt COMMENT "running app")

install(TARGETS shared EXPORT libs INCLUDES DESTINATION include)
install(FILES shared.h TYPE INCLUDE)
export(EXPORT libs FILE libs-targets.cmake NAMESPACE libs::)

# left out of "all": this source does not compile
add_library(broken STATIC EXCLUDE_FROM_ALL broken.cpp)

# an ALIAS in a link list carries its target's usage requirements
add_library(iface INTERFACE)
target_compile_definitions(iface INTERFACE FROM_ALIAS)
add_library(libs::iface ALIAS iface)
target_link_libraries(app PRIVATE libs::iface)

# an object library in a link list: its objects are linked, after they are built
add_library(extra OBJECT extra.cpp)
target_link_libraries(app PRIVATE extra)
