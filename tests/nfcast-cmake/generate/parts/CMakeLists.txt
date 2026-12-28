cmake_minimum_required(VERSION 3.23)
project(parts C CXX ASM)

# $<TARGET_OBJECTS:> outside the sources, and an object library's own install
add_library(obj OBJECT obj.cpp)
add_library(glued STATIC $<TARGET_OBJECTS:obj>)

# FILE_SET HEADERS: an include directory, and headers installed where they are below the base directory
add_library(hdrs INTERFACE)
target_sources(hdrs PRIVATE only-shown.h)
target_sources(hdrs INTERFACE FILE_SET HEADERS BASE_DIRS inc FILES inc/parts/hdr.h)

# a header that a custom command makes, named as a relative source while the source tree has an older one
add_custom_command(OUTPUT gen/made.h
  COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/made.h.in ${CMAKE_CURRENT_BINARY_DIR}/gen/made.h
  DEPENDS made.h.in)
add_executable(app main.c twice.S)
target_sources(app PRIVATE gen/made.h)
target_include_directories(app BEFORE PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(app PRIVATE glued hdrs)

add_subdirectory(off EXCLUDE_FROM_ALL)
add_subdirectory(sub)

# if(): an expansion that left nothing before MATCHES
if($ENV{NFCAST_UNSET_VARIABLE} MATCHES ".+")
  message(FATAL_ERROR "matched")
endif()
set(none "")
separate_arguments(none UNIX_COMMAND ${none})

# file(DOWNLOAD) of a local file
file(DOWNLOAD file://${CMAKE_CURRENT_SOURCE_DIR}/made.h.in ${CMAKE_CURRENT_BINARY_DIR}/fetched.h STATUS got)
list(GET got 0 code)
if(code OR NOT EXISTS ${CMAKE_CURRENT_BINARY_DIR}/fetched.h)
  message(FATAL_ERROR "download: ${got}")
endif()

install(TARGETS obj OBJECTS DESTINATION lib COMPONENT tools)
install(TARGETS hdrs FILE_SET HEADERS DESTINATION include/x)
install(DIRECTORY data DESTINATION share FILES_MATCHING REGEX "^.*[.](h|hpp)$")
install(DIRECTORY data DESTINATION doc REGEX "[.]hpp$" EXCLUDE)
