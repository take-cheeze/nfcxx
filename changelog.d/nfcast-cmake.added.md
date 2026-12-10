- nfcast-cmake (`lib/ast/cmake`): an interpreter for the CMake language on heap frames. Scripts run as concurrent tasks
  (`async`/`await`/`yield`; `execute_process` runs its processes while the other tasks go on; host commands can suspend).
  Function, block, directory and task scopes are layers over the scope below, and an async task sees the variables as they
  were when it started. Properties of every scope are shared live, with `define_property(... INHERITED)` chains. Its output
  matches CMake 3.28 on the test projects (`tests/nfcast-cmake/run.sh`, docs/notes/nfcast-cmake.md).
- nfcpoly: the language `"cmake"` (`lib/poly/nfcpoly_cmake.cpp`), with bound functions as commands, objects as handles and
  `nfcpoly(EVAL ...)` into the other languages (`tests/poly/cmake.cpp`).
