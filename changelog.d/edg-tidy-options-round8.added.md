- edg-tidy honours more clang-tidy 23 `CheckOptions`: `StringLikeClasses`, `IncludeStyle` and
  `AbseilStringsMatchHeader` of the `abseil-string-find-*` checks, which now have clang-tidy's fixes.
  `abseil-string-find-startswith` is off from C++20 on, as in clang-tidy.
- `modernize-use-integer-sign-comparison` honours `IncludeStyle` and `EnableQtSupport`, and looks through a
  written cast as clang-tidy does. An include added to a file with none goes on its first line.
- `modernize-use-std-print` honours `IncludeStyle`, `PrintHeader` and `StrictMode`.
- `modernize-use-std-format` now has `--fix` edits and honours `IncludeStyle`, `FormatHeader` and
  `StrictMode`. Neither it nor `modernize-use-std-print` adds the standard header for replacement
  functions of another library.
- `--fix` edits for `modernize-replace-auto-ptr`'s `std::move`, `modernize-replace-random-shuffle`,
  `misc-uniqueptr-reset-release` and `cppcoreguidelines-pro-bounds-constant-array-index`, with their
  `IncludeStyle` and `GslHeader` options. The array check now reports `std::array` subscripts.
- `--fix` edits for `modernize-use-std-numbers`, with its `IncludeStyle`.
- `cppcoreguidelines-pro-type-member-init` honours `UseAssignment` and now fixes the members a
  constructor leaves out.
- `modernize-avoid-bind` honours `PermissiveParameterList`.
