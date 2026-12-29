#!/usr/bin/env bash
# The command line, build/nfcmake ("nfcxx cmake", tools/cmake): configure with -D and the cache, --build (which configures
# again after a change), --install with --prefix and --component, -E and -P. run.sh runs this with the program it built.
#   cli.sh PROGRAM      (CMAKE=cmake cli.sh cmake checks the expectations against CMake itself)
[ $# = 1 ] || { echo "usage: cli.sh PROGRAM" >&2; exit 2; }
cm=$(command -v "$1") || { echo "no such program: $1" >&2; exit 2; }
case $cm in /*) ;; *) cm=$PWD/$cm ;; esac
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
cd "$tmp" || exit 2
unset CFLAGS CXXFLAGS LDFLAGS CMAKE_GENERATOR CMAKE_BUILD_PARALLEL_LEVEL DESTDIR
fail=0; n=0
is() {   # NAME GOT WANT
  n=$((n + 1))
  [ "$2" = "$3" ] || { echo "FAIL nfcast-cmake cli: $1"; printf '  got  %s\n  want %s\n' "$2" "$3"; fail=1; }
}

has() {  # NAME FILE TEXT
  n=$((n + 1))
  grep -qF -- "$3" "$2" || { echo "FAIL nfcast-cmake cli: $1"; printf '  no %s in:\n' "$3"; sed 's/^/    /' "$2"; fail=1; }
}

mkdir -p src/cmake
cat > src/CMakeLists.txt <<'EOF'
cmake_minimum_required(VERSION 3.20)
project(cli C)
include(cmake/words.cmake)
set(WHERE "" CACHE PATH "a path given on the command line")
option(LOUD "an option" OFF)
add_custom_command(OUTPUT stamp.h
  COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/stamp.h.in ${CMAKE_CURRENT_BINARY_DIR}/stamp.h
  DEPENDS stamp.h.in)
configure_file(config.h.in config.h)
add_executable(app main.c stamp.h)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
install(TARGETS app DESTINATION bin)
install(FILES readme DESTINATION share/doc COMPONENT docs)
EOF
echo 'set(WORD one)' > src/cmake/words.cmake
echo '#define STAMP 7' > src/stamp.h.in
printf '#define WORD "@WORD@"\n#define WHERE "@WHERE@"\n#cmakedefine01 LOUD\n' > src/config.h.in
printf '#include <stdio.h>\n#include "config.h"\n#include "stamp.h"\nint main(void) { printf("%%s %%d %%d %%d\\n", WORD, LOUD, STAMP, MORE); return 0; }\n' > src/main.c
echo hello > src/readme

# configure: -D before the project's own cache variables, a relative PATH, flags that the compile and the link both get
mkdir given
"$cm" -S src -B b -G Ninja -DWHERE=given -D LOUD:BOOL=ON "-DCMAKE_C_FLAGS=-DMORE=3" > configure.log 2>&1 || { cat configure.log; exit 1; }
is "the last line of configure" "$(tail -1 configure.log)" "-- Build files have been written to: $tmp/b"
is "a relative -D path" "$(grep '^WHERE:' b/CMakeCache.txt)" "WHERE:PATH=$tmp/given"
"$cm" --build b > build.log 2>&1 || { cat build.log; exit 1; }
is "the program" "$(b/app)" "one 1 7 3"

# the cache keeps what -D said
"$cm" b > /dev/null 2>&1
is "a second configure, of the build directory" "$(grep '^LOUD:' b/CMakeCache.txt)" "LOUD:BOOL=ON"
"$cm" -ULOU* b > /dev/null 2>&1
is "-U takes a glob" "$(grep '^LOUD:' b/CMakeCache.txt)" "LOUD:BOOL=OFF"

# a change to a file the configure read configures again in --build
sleep 1
echo 'set(WORD two)' > src/cmake/words.cmake
"$cm" --build b > build.log 2>&1 || { cat build.log; exit 1; }
is "after a change to an included file" "$(b/app)" "two 0 7 3"
is "nothing left to do" "$("$cm" --build b 2>&1 | tail -1)" "ninja: no work to do."
"$cm" --build b --target clean > /dev/null 2>&1
is "--target clean" "$(ls b/app 2>/dev/null)" ""
"$cm" --build b --clean-first -j 2 -t app > build.log 2>&1 || cat build.log
is "--clean-first" "$(b/app)" "two 0 7 3"

# --install builds nothing and takes a prefix
"$cm" --install b --prefix "$tmp/stage with space" > /dev/null 2>&1
is "--install --prefix" "$(cd "$tmp/stage with space" && find . -type f | sort | tr '\n' ' ')" "./bin/app ./share/doc/readme "
"$cm" --install b --prefix only --component docs > /dev/null 2>&1
is "--install --component" "$(cd only && find . -type f | sort | tr '\n' ' ')" "./share/doc/readme "
"$cm" -S src -B b --install-prefix "$tmp/configured" > /dev/null 2>&1
"$cm" --build b --target install > /dev/null 2>&1
is "--install-prefix and --target install" "$(cd configured && find . -type f | sort | tr '\n' ' ')" "./bin/app ./share/doc/readme "

# -P and -E
printf 'message("${A} ${CMAKE_SCRIPT_MODE_FILE}")\nexecute_process(COMMAND ${CMAKE_COMMAND} -E echo from echo)\n' > s.cmake
is "-P with -D" "$("$cm" -DA=b -P s.cmake 2>&1)" "b $tmp/s.cmake
from echo"
"$cm" -E make_directory d/e && "$cm" -E touch d/e/f && "$cm" -E copy_directory d g
is "-E copy_directory" "$(find g -type f)" "g/e/f"
is "-E env and chdir" "$("$cm" -E env K=v "$cm" -E chdir d sh -c 'echo $K $(basename $PWD)')" "v d"
"$cm" -E rm d/none > /dev/null 2>&1; is "-E rm of a missing file" $? 1
"$cm" -E rm -f d/none; is "-E rm -f of a missing file" $? 0
"$cm" -E compare_files src/readme src/stamp.h.in > /dev/null 2>&1; is "-E compare_files" $? 1

# what real projects configure, build and install with
mkdir -p lib/src lib/include/x lib/include/skip lib/extra
cat > lib/CMakeLists.txt <<'EOF'
cmake_minimum_required(VERSION 3.20)
project(lib C CXX)
add_library(ver SHARED src/ver.c)
set_target_properties(ver PROPERTIES VERSION 1.2.3 SOVERSION 1)
add_library(cxx STATIC src/cxx.cpp)
add_executable(use src/use.c)
target_link_libraries(use ver cxx)
target_include_directories(use PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
set_source_files_properties(src/use.c PROPERTIES OBJECT_DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/late.h)
add_custom_command(OUTPUT late.h COMMAND ${CMAKE_COMMAND} -E echo "#define LATE 1" > late.h VERBATIM)
add_custom_command(OUTPUT late.h APPEND COMMAND ${CMAKE_COMMAND} -E touch appended VERBATIM)
add_custom_target(late DEPENDS late.h)
add_dependencies(use late)
add_custom_target(alias ALL ${CMAKE_COMMAND} -E create_symlink use again DEPENDS use)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/w.txt hello)
file(SHA256 ${CMAKE_CURRENT_BINARY_DIR}/w.txt sum)
file(RENAME ${CMAKE_CURRENT_BINARY_DIR}/w.txt ${CMAKE_CURRENT_BINARY_DIR}/${sum})
file(GENERATE OUTPUT gen.txt CONTENT "made")
add_subdirectory(extra EXCLUDE_FROM_ALL)
install(TARGETS ver use DESTINATION bin)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/again ${CMAKE_CURRENT_BINARY_DIR}/gen.txt DESTINATION "share$<$<BOOL:0>:/no>")
install(DIRECTORY include/ DESTINATION include PATTERN skip EXCLUDE)
EOF
echo 'install(FILES CMakeLists.txt DESTINATION never)' > lib/extra/CMakeLists.txt
echo 'int ver(void) { return 3; }' > lib/src/ver.c
echo 'extern "C" int cxx(void) { return *new int(4); }' > lib/src/cxx.cpp
printf '#include <stdio.h>\n#include "late.h"\nint ver(void); int cxx(void);\nint main(void) { printf("%%d\\n", ver() + cxx() + LATE); return 0; }\n' > lib/src/use.c
echo h > lib/include/x/a.h; echo h > lib/include/skip/b.h
"$cm" -S lib -B lb -G Ninja > configure.log 2>&1 && "$cm" --build lb > build.log 2>&1 || { cat configure.log build.log; exit 1; }
is "a versioned shared library and a C++ static one, from C" "$(lb/use)" "8"
is "the soname" "$(cd lb && ls -d libver.so* | tr '\n' ' ')" "libver.so libver.so.1 libver.so.1.2.3 "
is "add_custom_command(APPEND)" "$(ls lb/appended)" "lb/appended"
is "file(SHA256) and file(RENAME)" "$(ls lb | grep -c '^2cf24dba')" "1"
"$cm" --install lb --prefix "$tmp/libstage" > /dev/null 2>&1
is "what is installed" "$(cd libstage && find . -type f -o -type l | sort | tr '\n' ' ')" \
  "./bin/libver.so ./bin/libver.so.1 ./bin/libver.so.1.2.3 ./bin/use ./include/x/a.h ./share/again ./share/gen.txt "
is "links stay links" "$(cd libstage && find . -type l | sort | tr '\n' ' ')" "./bin/libver.so ./bin/libver.so.1 ./share/again "

# ctest: it reads the testfiles in CMake's format; ours is beside the program
ct=$(dirname "$cm")/nfctest; [ "${CMAKE:-}" = cmake ] && ct=ctest
mkdir -p t/sub
cat > t/CMakeLists.txt <<'EOF'
cmake_minimum_required(VERSION 3.20)
project(t C)
include(CTest)
set(E ${CMAKE_COMMAND} -E)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/m.c "#include <string.h>\nint main(int c, char** v) { return c > 1 && strcmp(v[1], \"a;b\"); }\n")
add_executable(m ${CMAKE_CURRENT_BINARY_DIR}/m.c)
add_test(NAME target COMMAND m "a;b")
add_test(NAME setup COMMAND ${E} touch made)
add_test(NAME uses COMMAND ${E} cat made)
set_tests_properties(setup PROPERTIES FIXTURES_SETUP f)
set_tests_properties(uses PROPERTIES FIXTURES_REQUIRED f)
add_test(NAME willfail COMMAND ${E} false)
set_tests_properties(willfail PROPERTIES WILL_FAIL TRUE)
add_test(NAME skip COMMAND sh -c "exit 77")
set_tests_properties(skip PROPERTIES SKIP_RETURN_CODE 77)
add_test(NAME off COMMAND ${E} false)
set_tests_properties(off PROPERTIES DISABLED TRUE)
add_test(NAME slow COMMAND sleep 5)
set_tests_properties(slow PROPERTIES TIMEOUT 1 LABELS long)
add_test(NAME env COMMAND sh -c "echo $A")
set_tests_properties(env PROPERTIES ENVIRONMENT "A=1" ENVIRONMENT_MODIFICATION "A=string_append:2" PASS_REGULAR_EXPRESSION "^12")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/found.cmake "add_test(discovered \"${CMAKE_COMMAND}\" -E true)\n")
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES ${CMAKE_CURRENT_BINARY_DIR}/found.cmake)
add_subdirectory(sub)
EOF
echo 'add_test(NAME below COMMAND m)' > t/sub/CMakeLists.txt
"$cm" -S t -B tb -G Ninja > configure.log 2>&1 && "$cm" --build tb > build.log 2>&1 || { cat configure.log build.log; exit 1; }
results() { grep -a ' Test *#' | sed -e 's/^.* Test *#[0-9]*: //' -e 's/ *[0-9.]* sec$//' -e 's/ \.* */ /' | LC_ALL=C sort | tr '\n' ',' ; }
(cd tb && "$ct" > ../ct.log 2>&1); is "ctest fails when a test does" $? 8
is "the results" "$(results < ct.log)" "below Passed,discovered Passed,env Passed,off ***Not Run (Disabled),setup Passed,skip ***Skipped,slow ***Timeout,target Passed,uses Passed,willfail Passed,"
is "the summary" "$(grep 'tests passed' ct.log)" "89% tests passed, 1 tests failed out of 9"
is "-R brings the fixture's setup" "$(cd tb && "$ct" -R uses 2>&1 | results)" "setup Passed,uses Passed,"
is "-LE and -E" "$(cd tb && "$ct" -LE long -E 'skip|off' > ../ct.log 2>&1; echo $? "$(grep 'tests passed' ../ct.log)")" "0 100% tests passed, 0 tests failed out of 7"
is "--rerun-failed" "$(cd tb && "$ct" > /dev/null 2>&1; "$ct" --rerun-failed 2>&1 | results)" "slow ***Timeout,"
"$cm" --build tb --target test > ct.log 2>&1; rc=$?
is "the test target" "$([ $rc != 0 ] && echo failed) $(grep -c 'Test *#' ct.log)" "failed 10"

mkdir -p bt wd
printf 'cmake_minimum_required(VERSION 3.20)\nproject(bt C)\nadd_executable(say say.c)\n' > bt/CMakeLists.txt
printf '#include <stdio.h>\nint main(int c, char** v) { puts(c > 1 ? v[1] : "?"); return 0; }\n' > bt/say.c
is "--build-and-test" "$("$ct" --build-and-test "$tmp/bt" "$tmp/btb" --build-generator Ninja --build-options -DCMAKE_EXPORT_COMPILE_COMMANDS=ON --test-command say done 2>&1 | grep -cx done)" "1"
is "compile_commands.json" "$(grep -c '"file": ".*/say.c"' btb/compile_commands.json)" "1"
echo typed > wd/in
printf 'execute_process(COMMAND cat INPUT_FILE in OUTPUT_FILE out WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}/wd)\n' > io.cmake
"$cm" -P io.cmake
is "INPUT_FILE and OUTPUT_FILE are in the working directory" "$(cat wd/out)" "typed"

# find_package's config mode: a package from its build tree (export()) and from its install prefix
mkdir -p pk use
cat > pk/CMakeLists.txt <<'EOT'
cmake_minimum_required(VERSION 3.20)
project(pk VERSION 2.3.1 LANGUAGES C)
include(CMakePackageConfigHelpers)
add_library(pk pk.c)
target_include_directories(pk PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}> $<INSTALL_INTERFACE:include>)
install(TARGETS pk EXPORT pkT DESTINATION lib)
install(FILES pk.h DESTINATION include)
install(EXPORT pkT NAMESPACE pk:: FILE pkTargets.cmake DESTINATION lib/cmake/pk)
export(EXPORT pkT NAMESPACE pk:: FILE ${CMAKE_CURRENT_BINARY_DIR}/pkTargets.cmake)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/pkConfig.cmake "include(\"\${CMAKE_CURRENT_LIST_DIR}/pkTargets.cmake\")\n")
write_basic_package_version_file(pkConfigVersion.cmake COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/pkConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/pkConfigVersion.cmake DESTINATION lib/cmake/pk)
EOT
echo 'int pk(void);' > pk/pk.h
echo 'int pk(void) { return 7; }' > pk/pk.c
cat > use/CMakeLists.txt <<'EOT'
cmake_minimum_required(VERSION 3.20)
project(use C)
find_package(pk 2.1 REQUIRED)
find_package(pk REQUIRED)
message("${pk_FOUND} ${pk_VERSION}")
find_package(pk 3 QUIET)
message("3: ${pk_FOUND}")
add_executable(u u.c)
target_link_libraries(u pk::pk)
EOT
printf '#include <stdio.h>\n#include "pk.h"\nint main(void) { printf("%%d\\n", pk()); return 0; }\n' > use/u.c
{ "$cm" -S pk -B pkb -DCMAKE_INSTALL_PREFIX="$tmp/pki" && "$cm" --build pkb && "$cm" --install pkb; } > pk.log 2>&1
for from in "-DCMAKE_PREFIX_PATH=$tmp/pki" "-Dpk_DIR=$tmp/pkb"; do
  "$cm" -S use -B "u${from%%=*}" "$from" > use.log 2>&1
  is "find_package ${from%%=*}" "$(grep -x -e '3: 0' -e '1 2.3.1' use.log | tr '\n' ' ')" "1 2.3.1 3: 0 "
  "$cm" --build "u${from%%=*}" > /dev/null 2>&1
  is "and it links ${from%%=*}" "$("u${from%%=*}/u")" "7"
done

# a C++ only project names no C compiler: GenerateExportHeader took an unversioned one for too old and exported nothing
mkdir -p gx
printf 'cmake_minimum_required(VERSION 3.20)\nproject(gx CXX)\nmessage("c=[${CMAKE_COMPILER_IS_GNUCC}]")\n' > gx/CMakeLists.txt
is "no C compiler id without C" "$("$cm" -S gx -B gxb 2>&1 | grep '^c=')" "c=[]"

# the package as CMake installs one sets only per-configuration locations; a second build type shares the prefix
mkdir -p cfg/lib/cmake/q
echo 'int q(void) { return 9; }' > cfg/q.c
cc -c cfg/q.c -o cfg/q.o && ar rcs cfg/lib/libq.a cfg/q.o
printf 'add_library(q::q STATIC IMPORTED)\nset_property(TARGET q::q APPEND PROPERTY IMPORTED_CONFIGURATIONS RELEASE)\nset_target_properties(q::q PROPERTIES IMPORTED_LOCATION_RELEASE "%s")\n' "$tmp/cfg/lib/libq.a" > cfg/lib/cmake/q/qConfig.cmake
mkdir -p useq
printf 'cmake_minimum_required(VERSION 3.20)\nproject(useq C)\nfind_package(q REQUIRED)\nadd_executable(u u.c)\ntarget_link_libraries(u q::q)\n' > useq/CMakeLists.txt
printf '#include <stdio.h>\nint q(void);\nint main(void) { printf("%%d\\n", q()); return 0; }\n' > useq/u.c
for bt in "" Debug; do
  "$cm" -S useq -B "uq$bt" -DCMAKE_PREFIX_PATH="$tmp/cfg" -DCMAKE_BUILD_TYPE=$bt > useq.log 2>&1
  "$cm" --build "uq$bt" > /dev/null 2>&1
  is "an imported location of another configuration ($bt)" "$("uq$bt/u")" "9"
done
for bt in Release Debug; do
  { "$cm" -S pk -B "two$bt" -DCMAKE_BUILD_TYPE=$bt -DCMAKE_INSTALL_PREFIX="$tmp/two" && "$cm" --build "two$bt" && "$cm" --install "two$bt"; } > two.log 2>&1
done
is "one export file for each build type" "$(cd two/lib/cmake/pk && ls pkTargets-*.cmake | tr '\n' ' ')" "pkTargets-debug.cmake pkTargets-release.cmake "

# policies: NEW up to the policy version, unset after it
mkdir -p pol
printf 'cmake_minimum_required(VERSION 3.20)\nproject(pol NONE)\ncmake_policy(GET CMP0120 a)\ncmake_policy(GET CMP0148 b)\nmessage("p=[${a}][${b}]")\n' > pol/CMakeLists.txt
printf 'cmake_minimum_required(VERSION 3.10)\nproject(std CXX)\ncmake_policy(SET CMP0128 NEW)\ncmake_policy(PUSH)\ncmake_policy(POP)\nset(CMAKE_CXX_STANDARD 17)\nset(CMAKE_CXX_EXTENSIONS OFF)\nadd_library(s STATIC s.cpp)\n' > std.cmake
mkdir -p std && mv std.cmake std/CMakeLists.txt && echo 'int s;' > std/s.cpp
"$cm" -S std -B stdb -G Ninja > std.log 2>&1
is "POP keeps a policy SET before PUSH" "$(grep -c -- '-std=c++17' stdb/build.ninja)" "1"
is "cmake_policy(GET)" "$("$cm" -S pol -B polb 2>&1 | grep '^p=')" "p=[NEW][]"

# the user package registry
mkdir -p home/.cmake/packages/r reg usr
echo "$tmp/reg" > home/.cmake/packages/r/x
echo 'set(r_HERE yes)' > reg/rConfig.cmake
printf 'cmake_minimum_required(VERSION 3.20)\nproject(u NONE)\nfind_package(r QUIET)\nmessage("r=${r_FOUND} ${r_HERE}")\n' > usr/CMakeLists.txt
is "the package registry" "$(HOME="$tmp/home" "$cm" -S usr -B usrb 2>&1 | grep '^r=')" "r=1 yes"

# precompiled headers: built once, and read by the sources in place of the header
mkdir -p pch
printf 'cmake_minimum_required(VERSION 3.20)\nproject(pch C CXX)\nadd_library(p STATIC a.cpp b.c)\ntarget_precompile_headers(p PRIVATE <cstddef> own.h "$<$<COMPILE_LANGUAGE:CXX>:<vector$<ANGLE-R>>")\nadd_library(r STATIC a.cpp)\ntarget_precompile_headers(r REUSE_FROM p)\n' > pch/CMakeLists.txt
sed -i 's/PRIVATE <cstddef> own.h/PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:<cstddef$<ANGLE-R>>" own.h/' pch/CMakeLists.txt
echo 'typedef int own_t;' > pch/own.h
echo 'std::vector<std::size_t> v; own_t o;' > pch/a.cpp
echo 'own_t c;' > pch/b.c
"$cm" -S pch -B pchb -G Ninja -DCMAKE_CXX_FLAGS=-H -DCMAKE_C_FLAGS=-H > pch.log 2>&1
"$cm" --build pchb > pchbuild.log 2>&1; rc=$?
is "precompiled headers build and are used" "$rc $(grep -c '^! .*cmake_pch\.h.*gch' pchbuild.log)" "0 3"

# the installed files have INSTALL_RPATH, not the build tree's directories
mkdir -p rp/ext
echo 'int e(void) { return 1; }' > rp/ext/e.c
cc -shared -fPIC rp/ext/e.c -o rp/ext/libe.so
printf 'int e(void);\nint main(void) { return e() - 1; }\n' > rp/m.c
printf 'cmake_minimum_required(VERSION 3.20)\nproject(rp C)\nadd_executable(m m.c)\ntarget_link_libraries(m ${CMAKE_CURRENT_SOURCE_DIR}/ext/libe.so)\nadd_executable(w m.c)\ntarget_link_libraries(w ${CMAKE_CURRENT_SOURCE_DIR}/ext/libe.so)\nset_target_properties(w PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")\ninstall(TARGETS m w)\n' > rp/CMakeLists.txt
"$cm" -S rp -B rpb -DCMAKE_INSTALL_PREFIX="$tmp/rpi" > rp.log 2>&1
"$cm" --build rpb >> rp.log 2>&1; "$cm" --install rpb >> rp.log 2>&1
rpath() { readelf -d "$1" | sed -n 's/.*R[UN]*PATH.*\[\(.*\)\].*/\1/p' | sed 's/:*$//'; }
is "the build tree's RPATH" "$(rpath rpb/m) $(rpath rpb/w)" "$tmp/rp/ext $tmp/rp/ext"
is "the installed RPATH" "[$(rpath rpi/bin/m)] [$(rpath rpi/bin/w)]" '[] [$ORIGIN/../lib]'

# ctest --output-junit
"$ct" --test-dir tb --output-junit "$tmp/junit.xml" > junit.log 2>&1
is "--output-junit" "$(grep -c '<testcase ' junit.xml) $(sed -n 's/^\ttests="\([0-9]*\)"/\1/p' junit.xml)" "10 10"

# --preset, --list-presets, -N and -L
mkdir pre
printf 'cmake_minimum_required(VERSION 3.20)\nproject(pre C)\nset(SHOWN s CACHE STRING "shown")\nset(HIDDEN h CACHE STRING "advanced")\nmark_as_advanced(HIDDEN)\nmessage(STATUS "A=${A} env=$ENV{FOO}")\nadd_executable(m m.c)\nenable_testing()\nadd_test(NAME one COMMAND m)\nadd_test(NAME two COMMAND m)\n' > pre/CMakeLists.txt
echo 'int main(void) { return 0; }' > pre/m.c
cat > pre/CMakePresets.json <<'JSON'
{"version": 6,
 "configurePresets": [
  {"name": "base", "hidden": true, "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}",
   "environment": {"FOO": "f-$penv{NOT_SET}x"}, "cacheVariables": {"A": "from-base"}},
  {"name": "dev", "displayName": "Developer", "inherits": "base", "cacheVariables": {"A": "$env{FOO}"}},
  {"name": "off", "inherits": "base", "condition": {"type": "equals", "lhs": "${hostSystemName}", "rhs": "Windows"}}],
 "buildPresets": [{"name": "dev", "configurePreset": "dev", "targets": ["m"]}],
 "testPresets": [{"name": "dev", "configurePreset": "dev", "filter": {"include": {"name": "tw"}}}]}
JSON
(cd pre && "$cm" --list-presets) > list.log 2>&1
is "--list-presets" "$(grep '"' list.log)" '  "dev" - Developer'
(cd pre && "$cm" --preset dev && "$cm" --build --preset dev && "$ct" --preset dev) > preset.log 2>&1
has "a configure preset's variables and environment" preset.log "A=f-x env=f-x"
has "a test preset's filter" preset.log "out of 1"
(cd pre && "$cm" --preset off) > off.log 2>&1
has "a disabled preset" off.log 'Could not use disabled preset "off"'
"$cm" -N -L pre/out/dev > l.log 2>&1
is "-L leaves out the advanced" "$(grep -c '^SHOWN:STRING=s\|^HIDDEN' l.log)" 1
"$cm" -N -LAH pre/out/dev > lah.log 2>&1
is "-LAH has the advanced and the help" "$(grep -B1 '^HIDDEN' lah.log | tr '\n' ' ')" "// advanced HIDDEN:STRING=h "

# what is not supported is refused
"$cm" -S src -B other -G "Unix Makefiles" > refused.log 2>&1
[ "${CMAKE:-}" = cmake ] || is "another generator is refused" "$? $(ls other 2>/dev/null)" "1 "

[ $fail = 0 ] && echo "ok   nfcast-cmake cli: $n checks passed"
exit $fail
