cmake_minimum_required(VERSION 3.25)
project(graph LANGUAGES NONE)
# Plain CMake that nfcast-cmake runs out of order (its dependency graph): it must print what CMake prints running it in order.
set(W ${CMAKE_CURRENT_BINARY_DIR}/w)
file(MAKE_DIRECTORY ${W})

# independent generators run together; each check waits only for its own process
foreach(n alpha beta gamma)
  execute_process(COMMAND sh -c "sleep 0.2; printf '%s-out' ${n}" OUTPUT_VARIABLE out_${n} RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "${n} failed")
  endif()
  string(TOUPPER "${out_${n}}" up)
  list(APPEND ALL ${up})
endforeach()
message("all: ${ALL}")

# a function and a macro whose arguments are pending
function(describe what value out)
  string(LENGTH "${value}" len)
  set(${out} "${what}=${value} (${len})" PARENT_SCOPE)
endfunction()
macro(shout var)
  string(TOUPPER "${${var}}" ${var})
endmacro()
execute_process(COMMAND sh -c "sleep 0.1; echo hello" OUTPUT_VARIABLE greet OUTPUT_STRIP_TRAILING_WHITESPACE)
describe(greeting "${greet}" D)
shout(greet)
message("${D} / ${greet}")

# files: what a process writes, configure_file and file(READ) read after it
execute_process(COMMAND sh -c "sleep 0.1; echo 'v=@VERSION@' > ${W}/in.txt")
set(VERSION 1.2)
configure_file(${W}/in.txt ${W}/out.txt @ONLY)
file(READ ${W}/out.txt conf)
message("configured: ${conf}")

# the loop goes on while the deferred commands keep the values they read
set(acc "")
foreach(i RANGE 1 3)
  execute_process(COMMAND sh -c "echo x${i}" OUTPUT_VARIABLE o OUTPUT_STRIP_TRAILING_WHITESPACE)
  string(APPEND acc "${o}:${i};")
endforeach()
message("acc: ${acc}")

# a while loop over a pending value
execute_process(COMMAND echo 3 OUTPUT_VARIABLE count OUTPUT_STRIP_TRAILING_WHITESPACE)
set(k 0)
while(k LESS count)
  math(EXPR k "${k} + 1")
endwhile()
message("counted to ${k}")

# uncaptured output is printed in order
message("before child")
execute_process(COMMAND sh -c "sleep 0.1; echo child-stderr >&2" OUTPUT_QUIET)
message("after child")

# return(PROPAGATE) of a pending value
function(pick out)
  execute_process(COMMAND echo picked OUTPUT_VARIABLE v OUTPUT_STRIP_TRAILING_WHITESPACE)
  set(${out} "${v}")
  return(PROPAGATE ${out})
endfunction()
pick(P)
message("P=${P}")

# deferred warnings keep their call stacks
function(warn_later)
  execute_process(COMMAND echo w OUTPUT_VARIABLE w OUTPUT_STRIP_TRAILING_WHITESPACE)
  message(WARNING "deferred warning ${w}")
  if(w STREQUAL "w")
    message(WARNING "from a deferred block")
  endif()
endfunction()
warn_later()

# cmake_parse_arguments in a deferred call; a list built from pending values
function(opts)
  cmake_parse_arguments(O "FLAG" "NAME" "ITEMS" ${ARGN})
  message("flag=${O_FLAG} name=${O_NAME} items=${O_ITEMS}")
endfunction()
execute_process(COMMAND echo n1 OUTPUT_VARIABLE nm OUTPUT_STRIP_TRAILING_WHITESPACE)
opts(FLAG NAME ${nm} ITEMS a b)
list(LENGTH ALL nall)
message("nall=${nall}")
