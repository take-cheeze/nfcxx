- The Path B borrow checker has contracts for more of what first-party code calls: `std::string`'s positional
  `compare`, the `find_first_of` family, `insert`, `erase`, `replace`, `assign`, `swap`, `back`, `front`, `at`,
  `pop_back`, `copy`, `std::stoi`/`stol`/`stoul`/`stoll`/`stoull`/`stod`/`stof` and `to_string` of a float
  (`scripts/pathb-string.effects`), `std::initializer_list::begin`/`end`/`size`, and `std::function`'s default, copy
  and move constructors, destructor, assignment, `operator bool` and `operator()` with scalar arguments
  (`scripts/pathb-containers.effects`). A `std::function` built from a callable, `operator()` with a pointer argument,
  `std::optional` and `std::string_view` stay refused, with the reasons in `docs/notes/pathb-borrowck.md`.
