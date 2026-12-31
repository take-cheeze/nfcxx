edg-tidy: `--fix` writes more of what clang-tidy 23 writes. `misc-include-cleaner` puts its `#include` above the first other
directive and on the use clang-tidy walks to first, and keeps a guarded `bits/` header. A lambda's trailing return type and an
implicit conversion from `bool` keep a `_t` name only where the operands share it, and lambdas inside generic lambdas get a
type. New fixes: conditional returns and assignments of a boolean literal, `x && false`, `redundant-qualified-alias`, nested
`if` under a declaring condition. `qualified-auto` leaves the written `auto &` alone, and `braces-around-statements` closes
after the last `catch` of a `try`.
