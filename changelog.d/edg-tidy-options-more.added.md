- edg-tidy honours 272 of clang-tidy 23's 530 check options (165 before), many more `--fix` edits match clang-tidy's,
  and fewer findings differ on real code. A discovered `.clang-tidy` with an unknown key is now rejected, as
  clang-tidy rejects it. `tests/edg-tidy/run.sh`.
