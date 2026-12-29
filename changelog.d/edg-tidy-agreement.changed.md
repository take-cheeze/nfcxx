- edg-tidy agrees with clang-tidy far more often: expression, declaration and rarely firing checks were compared
  again, and token checks no longer report in preprocessor branches that are not compiled. `tests/edg-tidy/run.sh`.
