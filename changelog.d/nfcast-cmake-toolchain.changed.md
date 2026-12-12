- nfcast-cmake: a compiler given before `project()` (a toolchain file's, or `-DCMAKE_C_COMPILER=`) is kept, and the default
  compiler is set only when C or CXX is enabled. Executables take `CMAKE_EXECUTABLE_SUFFIX` (`.js` for Emscripten), static
  libraries use `CMAKE_AR` and `CMAKE_RANLIB`, and a cross-compiling custom command runs its executable under
  `CMAKE_CROSSCOMPILING_EMULATOR`. The Emscripten configure of the EDG front end takes about 0.63 s here, against about 1.35 s
  for `emcmake cmake` (`docs/notes/nfcast-cmake.md`, "Generating build files").
