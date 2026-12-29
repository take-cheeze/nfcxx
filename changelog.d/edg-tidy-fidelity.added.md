- edg-tidy accepts every clang-tidy 23 check name outside `clang-analyzer-*` and Objective-C (`misc-include-cleaner` and
  `google-upgrade-googletest-case` added, both approximations), and a per-check audit brings many checks' findings much closer to
  clang-tidy's. `tests/edg-tidy/run.sh`.
