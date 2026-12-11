- nfcast-cmake: `find_package()` in module mode (`Find<Pkg>.cmake` on `CMAKE_MODULE_PATH`, with the `<Pkg>_FIND_*` variables and
  REQUIRED, QUIET and COMPONENTS as CMake sets them). `get_property(... CACHE ...)` of a missing entry is not set rather than an
  error, and message paragraphs print without an indented blank line.
