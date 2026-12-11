- nfcast-cmake (`lib/ast/cmake`): an interpreter for the CMake language on heap frames. Plain sequential CMake runs
  concurrently through a dependency graph: `execute_process` starts its processes and the commands after it go on while
  they run, as long as their files do not overlap (paths are inferred from COMMAND, WORKING_DIRECTORY and the input/output
  files). Function, block and directory scopes are layers over the scope below, and deferred commands keep the values they
  saw when deferred. Properties of every scope are shared live, with `define_property(... INHERITED)` chains. Its output
  matches CMake 3.28 on the test projects (`tests/nfcast-cmake/run.sh`, docs/notes/nfcast-cmake.md).
- nfcpoly: the language `"cmake"` (`lib/poly/nfcpoly_cmake.cpp`), with bound functions as commands, objects as handles and
  `nfcpoly(EVAL ...)` into the other languages (`tests/poly/cmake.cpp`).
