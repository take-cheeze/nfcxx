cmake_minimum_required(VERSION 3.20)
project(compat C CXX)

# '.' matches a newline, and a long input does not overflow the matcher
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/long.h" "#define MAJOR 1\n")
foreach(i RANGE 9999)
  file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/long.h" "// padding line\n")
endforeach()
file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/long.h" "#define MINOR 2\n")
file(READ "${CMAKE_CURRENT_BINARY_DIR}/long.h" text)
string(REGEX MATCH ".*define MAJOR *([0-9]+).*define MINOR *([0-9]+)" m "${text}")
message("version ${CMAKE_MATCH_1}.${CMAKE_MATCH_2} of ${CMAKE_MATCH_COUNT}")
string(REGEX MATCHALL "[a-z]+[0-9]?" all "ab1 cd; ef2")
string(REGEX REPLACE "(a|ab)(c?)([^;]*)" "<\\1,\\2,\\3>" r "abcd;acd;abd")
string(REGEX REPLACE "^x+" "-" s "xxaxx")
message("${all} | ${r} | ${s}")
if("a.b/c[1]" MATCHES "^(.*)\\.(.*)/[a-z]\\[([^]]+)\\]$")
  message("${CMAKE_MATCH_1} ${CMAKE_MATCH_2} ${CMAKE_MATCH_3}")
endif()

# the arguments of cmake_parse_arguments are lists
set(multi LANGUAGES)
cmake_parse_arguments(P "" "" "${multi}" "LANGUAGES;C;CXX")
message("languages ${P_LANGUAGES}; unparsed ${P_UNPARSED_ARGUMENTS}")

# try_compile(<result> <dir> SOURCES ...), with the compiler's message in the output
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/probe.cpp" "#error found \"here\"\n")
try_compile(ok "${CMAKE_CURRENT_BINARY_DIR}" SOURCES "${CMAKE_CURRENT_BINARY_DIR}/probe.cpp" OUTPUT_VARIABLE out)
string(REGEX REPLACE ".*#error found \"([^\"]*)\".*" "\\1" found "${out}")
message("compiled ${ok}, ${found}")

# file(COPY)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/from/a.txt" a)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/from/b.dat" b)
file(COPY "${CMAKE_CURRENT_BINARY_DIR}/from" DESTINATION to)
file(COPY "${CMAKE_CURRENT_BINARY_DIR}/from/" DESTINATION flat FILES_MATCHING PATTERN "*.txt")
file(GLOB_RECURSE copied RELATIVE "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/to/*" "${CMAKE_CURRENT_BINARY_DIR}/flat/*")
list(SORT copied)
message("copied ${copied}")

message("${CMAKE_GENERATOR} ${CMAKE_COMPILER_IS_GNUCXX}")
source_group(nothing FILES none)

# COMPILE_DEFINITIONS are flags, passed as written
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/def.c" "#ifndef WANTED\n#error no\n#endif\nint main(void) { return 0; }\n")
try_compile(ok2 "${CMAKE_CURRENT_BINARY_DIR}" SOURCES "${CMAKE_CURRENT_BINARY_DIR}/def.c" COMPILE_DEFINITIONS -DWANTED -pedantic)
message("flags ${ok2}")

# an unset variable in a list of conditions is false
include(CMakeDependentOption)
cmake_dependent_option(DEP "d" ON "BUILD_TESTING;CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR" OFF)
message("dependent ${DEP}")

# LINK_LIBRARIES names get -l
include(CheckSymbolExists)
set(CMAKE_REQUIRED_LIBRARIES m)
check_symbol_exists(lrintf "math.h" HAVE_LRINTF)
message("lrintf ${HAVE_LRINTF}")

# a property set on a path with ".." belongs to the same source
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/from/../a.c" PROPERTIES MARK seen)
get_source_file_property(mark "${CMAKE_CURRENT_BINARY_DIR}/a.c" MARK)
message("mark ${mark}")

include(CheckCSourceRuns)
unset(CMAKE_REQUIRED_LIBRARIES)
check_c_source_runs("int main(void) { return 0; }" RUNS)
check_c_source_runs("int main(void) { return 1; }" RUNS_NOT)
message("runs [${RUNS}] [${RUNS_NOT}]")
try_run(code built SOURCE_FROM_CONTENT x.c "int main(void) { return 3; }")
message("try_run ${code} ${built}")

# if(): an expansion that left nothing before MATCHES
set(nothing "")
if($ENV{NFCAST_UNSET_VARIABLE} MATCHES ".+")
  message("matches: true")
else()
  message("matches: false")
endif()
if(${nothing} MATCHES "x" OR TRUE)
  message("or: true")
endif()
set(left ${nothing})
separate_arguments(left UNIX_COMMAND ${nothing})
message("separated: [${left}]")
