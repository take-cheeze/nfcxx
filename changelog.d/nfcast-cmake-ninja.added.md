- nfcast-cmake: after a configure, the engine writes `build.ninja` (`State::generate_ninja`, run by the driver): compile and
  link edges with depfiles, static, shared and executable targets, custom commands and targets, `add_dependencies`, the
  per-directory `all` targets, and the generator expressions for configurations, languages, targets and interfaces. The
  driver's configure and generate steps match CMake 3.28 on `3rd/edg` (`docs/notes/nfcast-cmake.md`, "Generating build files").
  Install rules: TARGETS, FILES, PROGRAMS and DIRECTORY (see the docs); EXPORT and CODE are not generated.
