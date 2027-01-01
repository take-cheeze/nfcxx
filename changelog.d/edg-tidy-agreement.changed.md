- edg-tidy agrees with clang-tidy far more often: expression, declaration and rarely firing checks were compared
  again, and token checks no longer report in preprocessor branches that are not compiled.
  `readability-function-size` has no parameter limit unless `ParameterThreshold` sets one. `tests/edg-tidy/run.sh`.
