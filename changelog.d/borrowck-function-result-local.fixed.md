- Borrow checker: a `std::string` (or other aggregate) result of a `std::function` call into a local
  (`std::string low = reg(), odd = reg();`) is initialized by the call; the `read external` contract no longer claims the result
  buffer as the function object (21 false `uninitialized` errors in tools/lean/lean_lower.cpp). `string_to_number` and
  `Builder::free_index` initialize an out-parameter and a struct that the checker could not show set (no behaviour change).
  `tests/pathb-borrow/functions/function_aggregate_local_ok.cpp`.
