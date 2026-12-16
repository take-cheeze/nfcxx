- The Path B borrow checker has contracts for more library calls first-party code makes (`docs/notes/pathb-borrowck.md`, "Library
  contracts, third batch"): `std::unique_ptr` with a deleter (`reset`, `release`, move, `operator bool`), `std::istreambuf_iterator<char>`,
  `std::string` range constructors, `std::vector` comparisons, `std::sort`, `reverse`, `fill`, `find`, `accumulate` and `copy` over vector
  iterators, `std::filesystem::path` and the common filesystem calls, and libc process and stdio calls (`setpgid`, `setsid`, `getpgid`,
  `fgetc`, `fseek`, ...). A `byval` argument may hold a `uses` or `loaded` pointer. `ioctl`, `fcntl`, `poll`, `select`, `signal` and
  callback overloads of the algorithms stay refused.
