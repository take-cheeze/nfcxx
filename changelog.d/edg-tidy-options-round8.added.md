- edg-tidy honours more clang-tidy 23 `CheckOptions`: `StringLikeClasses`, `IncludeStyle` and
  `AbseilStringsMatchHeader` of the `abseil-string-find-*` checks, which now have clang-tidy's fixes.
  `abseil-string-find-startswith` is off from C++20 on, as in clang-tidy.
