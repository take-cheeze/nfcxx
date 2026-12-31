- edg-tidy agrees with clang-tidy in more places: the `IgnoreMacros` options apply to macros defined in headers,
  and `cppcoreguidelines-interfaces-global-init` leaves variables in a linkage specification.
  `misc-const-correctness` reports the lambdas of function templates and takes `v.p->x` through a `unique_ptr`
  to write `v`.
  It also looks into `if constexpr` and into instantiations.
- `misc-include-cleaner` takes `<ctime>` to provide `gmtime_r` and `localtime_r`, knows more `PRI` macros, and leaves
  the later names of `int a, b, c;`.
- `modernize-avoid-c-arrays` reports `T (&a)[n]` and `unique_ptr<T[]>` where clang-tidy does, and no longer braced
  `return`s, `operator new[]` or subscripts after `sizeof` or `<`.
- `readability-braces-around-statements` asks for braces around `do` bodies and empty statements.
