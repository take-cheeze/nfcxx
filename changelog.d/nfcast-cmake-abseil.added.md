- nfcast-cmake: abseil configures and generates with the Ninja generator, and its build and install match `cmake -G Ninja`
  (`docs/notes/nfcast-cmake.md`, "Generating build files"). New: `find_library()` and `find_path()`; `install(EXPORT)` and
  `install(TARGETS ... EXPORT)` (a simplified export file); `install(DIRECTORY ... FILES_MATCHING PATTERN ... EXCLUDE)`;
  `install(FILES ... RENAME)`; `cxx_std_NN` compile features set the standard; `CMAKE_<LANG>_COMPILER_LAUNCHER`;
  `CMAKE_INSTALL_PREFIX` defaults to `/usr/local`; `CMAKE_LIBRARY_ARCHITECTURE` and `CMAKE_SIZEOF_VOID_P` after a language
  is enabled; `$<PLATFORM_ID:...>`. Fixed: `file(RELATIVE_PATH)` keeps the slash after a run of `..`, and
  `get_filename_component(... ABSOLUTE)` collapses `.` and `..`.
