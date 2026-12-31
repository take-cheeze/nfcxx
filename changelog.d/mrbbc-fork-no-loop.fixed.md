- mrbbc runtime: a child of `fork` no longer makes a libuv loop when the process never used one. On libuv 1.45 to 1.48 the
  loop starts an io_uring whose kernel thread polls on a processor of its own; nfld's writer processes each paid for one
  (a debug link goes from 126 to 113 ms, a PIE link from 92 to 80 ms).
