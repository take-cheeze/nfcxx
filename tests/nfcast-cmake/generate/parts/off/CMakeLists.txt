add_executable(never never.c)
add_custom_target(never_too ALL COMMAND ${CMAKE_COMMAND} -E false)
