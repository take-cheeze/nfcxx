- edg-tidy honours more clang-tidy 23 `CheckOptions`: `StringLikeClasses`, `IncludeStyle` and
  `AbseilStringsMatchHeader` of the `abseil-string-find-*` checks, which now have clang-tidy's fixes.
  `abseil-string-find-startswith` is off from C++20 on, as in clang-tidy.
- `modernize-use-integer-sign-comparison` honours `IncludeStyle` and `EnableQtSupport`, and looks through a
  written cast as clang-tidy does. An include added to a file with none goes on its first line.
- `modernize-use-std-print` honours `IncludeStyle`, `PrintHeader` and `StrictMode`.
