- edg-tidy reports closer to clang-tidy 23 on real code: `bugprone-macro-parentheses` (replacement lists, and only
  the arguments clang-tidy checks), `bugprone-implicit-widening-of-multiplication-result` (constant products and
  pointer offsets), `bugprone-branch-clone` (switch cases, `?:`, empty branches),
  `fuchsia-statically-constructed-objects`, `fuchsia-overloaded-operator` (`new`, `delete`, other assignments),
  `modernize-make-unique`/`-shared` (`reset` on members), `performance-no-automatic-move`,
  `readability-avoid-return-with-void-value` in lambdas, and fewer false findings from
  `readability-named-parameter`, `readability-inconsistent-ifelse-braces` with `if constexpr`,
  `performance-no-int-to-ptr` on `MAP_FAILED` and `llvmlibc-implementation-in-namespace`.
