- nfcxx: `-iquote DIR` and `-idirafter DIR` (separate and joined) take DIR as an include directory instead of an input
  file, and `-ffunction-sections`/`-fdata-sections` reach the C compile of the gcc backend instead of being rejected by
  eccp (CMake's release flags with `--gc-sections`; `tests/cxx-driver/run.sh`, `docs/notes/cxx-driver.md`).
