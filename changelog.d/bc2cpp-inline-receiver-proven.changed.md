- bc2cpp: an inlined block loop (`each`, `map`, `select`, `inject`, `sort_by`, `&:sym`, ...) whose receiver the
  class flow proves is exactly an Array (or Hash) drops its "expected Array receiver" TypeError tripwire; a
  receiver that may be nil or another class keeps it. This saves 6.2 KB on the Wio (976 B internal flash,
  5.2 KB QSPI). `BC2CPP_INLINE_RECEIVER_PROVEN=0` keeps every tripwire.
