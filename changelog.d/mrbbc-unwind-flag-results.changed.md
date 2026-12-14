- mrbbc: more calls carry a pending exit in their result instead of a call of `mrbbc_unwinding` after them: a send of a
  name that is both a program method and a builtin (`mrbbc_find_and_call_nb` returns -1 when no method is found), the
  shared `initialize` dispatcher, and `===`, `=~`, `is_a?` and `respond_to?` (`mrbbc_regex_send_u`, `mrbbc_reflect_u`,
  `mrbbc_respond_to_u`).
