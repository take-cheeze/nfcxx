- edg-tidy honours more of clang-tidy 23's `CheckOptions`, among them `google-readability-todo.Style` (with its
  fix), `bugprone-signal-handler.AsyncSafeFunctionSet`, `altera-unroll-loops.MaxLoopIterations`,
  `bugprone-reserved-identifier.Invert`, the chained-conditional and relaxed De Morgan options of
  `readability-simplify-boolean-expr`, and the element-type limits of `modernize-min-max-use-initializer-list`.
  Several defaults now match clang-tidy (nested `std::max` of strings, chained conditionals, `const` written by a
  macro, external functions in signal handlers).
- `scripts/setup-edg-tidy.sh` builds edg-tidy with profile-guided optimization when `EDG_TIDY_PGO=1`, and where
  transparent huge pages are given on request edg-tidy asks glibc for them.
- edg-tidy no longer differs from clang-tidy on braces for an `if` or `while` inside a macro argument, on a boolean
  literal spelled inside a macro argument, on a `const`-qualified convertible parameter pair, and writes `constant`
  for a floating constant given to `bool`.
