- The Path B borrow checker models `noreturn` calls (`docs/notes/pathb-borrowck.md`, "noreturn"). A call-effects
  contract may say `(nothrow noreturn)` or `(may-throw noreturn)` (the three parsers accept it; `exit`, `_exit`, `_Exit`,
  `quick_exit`, `abort` and the `std::__throw_*` helpers say it), and `--infer-summaries` marks a function that no normal
  return reaches. The path after a call to such a function is dead, so a `[[noreturn]] void fail(...)` on an error path no
  longer leaves an `sret` buffer or an output argument uninitialized at the function exit; the function gets its summary
  and its callers are no longer refused. Exceptional edges, live drop obligations at a may-throw call and the reads before
  the call are still checked, and a summary that says `noreturn` over a body with a reachable return is
  `contract-noreturn-returns`.
