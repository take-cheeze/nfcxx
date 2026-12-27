- CI starts fewer jobs for the same tests: the short C++ suites run side by side in one leg (four before), the uop suites in one
  (three before), and the mrbbc runtime suites of the three value layouts in one (two before). `tests/pathb-egraph/run.sh` checks
  its files in parallel (`EGRAPH_JOBS`), and the SYCL leg restores its cached Chromium again.
