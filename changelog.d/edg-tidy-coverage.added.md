- edg-tidy: 456 of clang-tidy 23's 458 check names outside `clang-analyzer-*` and Objective-C (was 439), many more findings matching
  clang-tidy, semantic findings in headers, and fixes for a C++20 segfault and an endless loop in the EDG front end as edg-tidy
  builds it. A front-end crash or timeout keeps the token-check findings. `tests/edg-tidy/run.sh`.
