add_executable(tool tool.cpp)
install(TARGETS tool RUNTIME DESTINATION bin COMPONENT tools EXCLUDE_FROM_ALL)
