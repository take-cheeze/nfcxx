- Path B borrow checker: the arm of a conditional temporary's guard test that the flag's value rules out (the flag is stored 1 on
  every path, as in `new T(args)` with a by-value `std::string` parameter) is no path; it was followed with the temporary still
  live and reported as `missing-drop` (`lib/ast/nfcast_nodes.cpp` `Cloner::make`); `tests/pathb-borrow/members/new_by_value_arg_*.cpp`.
