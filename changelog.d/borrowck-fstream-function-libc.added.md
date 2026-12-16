- Borrow checker (`scripts/pathb-borrowck.rb`): contracts for `std::ifstream`, `std::ofstream`, `std::fstream` and
  `std::istringstream` (construction, `open`/`close`/`is_open`, `read`, `write`, `getline`, extraction, `seekg`/`tellg`/`seekp`/
  `tellp`, `rdbuf`, the `std::basic_ios` state queries through the virtual base), `std::endl` and `std::flush` through the new
  `(manipulator void)` argument form, `std::string_view` modeled as an iterator under the string's loan, `std::function`
  `operator()` with an aggregate result (the template mode `result`) and a reference argument that is external memory, and the
  libc sleep, path and process calls (`nanosleep`, `usleep`, `sleep`, `getcwd`, `chdir`, `rmdir`, `rename`, `lseek`, `dup`,
  `pipe`, `fork`, `setenv`); `tests/pathb-borrow/fstreams/`. `docs/notes/pathb-borrowck.md`.
