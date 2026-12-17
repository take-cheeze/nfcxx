- The borrow checker infers `(success nonzero)` for a function whose out-parameter is written exactly where it returns
  true (or a nonzero `int`, or, as `(success zero)`, 0). `bool parse(const In &, Out *out)` that writes `*out` only on
  success gets the summary `(init Out)` with `(success nonzero)`, verified at every `return` node of the body, so
  `Out o; if (parse(in, &o)) use(o);` and `if (!parse(in, &o)) return; use(o);` check without initializing `o` first, while
  a call whose result is ignored, a read in the failure arm or a function that writes on only some success paths still
  report `uninitialized`. The form is parsed by the checker, the QBE emitter and its oracle. `string_to_number` and
  `raw_equal` in `lib/ast/nfcast_core.cpp` no longer need their `= 0` initializers (`docs/notes/pathb-borrowck.md`,
  "Out-parameters written on success").
