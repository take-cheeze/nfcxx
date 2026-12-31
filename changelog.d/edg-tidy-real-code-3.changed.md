- edg-tidy reports more like clang-tidy on real code: `misc-no-recursion` follows calls through template
  instantiations and lambdas; the use-ranges, `performance-inefficient-vector-operation`,
  `modernize-use-integer-sign-comparison`, `readability-implicit-bool-conversion`, make-shared/make-unique and
  redundant-parentheses checks report fewer findings that clang-tidy does not.
