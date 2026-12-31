- edg-tidy's `--fix` follows clang-tidy 23's more closely: it now fixes `modernize-pass-by-value` and
  `performance-unnecessary-copy-initialization`, writes `-> auto` for generic lambdas, puts an added `#include`
  where clang-tidy does, adds `const` to more declarations, and takes `std::min`/`std::max` of a named constant.
