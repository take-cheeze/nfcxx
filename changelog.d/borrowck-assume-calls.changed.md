- `-fborrowck` checks the rest of a function that calls one it knows nothing of, where it left the function unchecked: such a call is
  taken as opaque (`--assume-calls` of the checker), and a note says how many functions were checked in part. The strict mode of the
  census and the CI gate is unchanged. `NFCXX_BORROWCK_ASSUME=0` gives the old behaviour.
- `-fborrowck` reports no loan conflict for valid C++ that keeps two pointers to one object, no uninitialized read for a variable that
  a callee sets (`int n; in >> n;`), and no error on a path where a pointer was tested null.
- The borrow checker no longer mixes up the states of two paths that shared a page (`BorrowState#share`), which gave false `use-after-scope`
  errors.
