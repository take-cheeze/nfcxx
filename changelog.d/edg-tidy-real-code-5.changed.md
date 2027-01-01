- edg-tidy agrees with clang-tidy in more places: integer literals a cast turns into `bool` or a null pointer
  (`modernize-use-bool-literals`, `modernize-use-nullptr`, which also knows pointer aliases and `0L`),
  `modernize-loop-convert` (`0u`, iterators, `.at(i)`), `modernize-return-braced-init-list` on literal classes,
  `performance-unnecessary-copy-initialization` on `const` copies, `cppcoreguidelines-pro-type-member-init`
  (nested records, arrays, bases), `misc-const-correctness` on uninitialized class locals,
  `fuchsia-default-arguments-calls` on default member initializers, `readability-redundant-string-init` and
  `readability-container-data-pointer`. Fewer false findings from `google-readability-casting` on
  `int (&a)[4]`, narrowing inside macro invocations and `readability-redundant-nested-if` with conversion
  operators.
