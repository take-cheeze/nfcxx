- mrbbc: the reference-count verifier passes the lowering suite under GC stress (`MRBBC_GC_THRESHOLD=1`) with both backends.
  Counted now: Float upvar boxes, Time and Complex results, gem frame and item stores, and items pushed by `product`, `zip`,
  `transpose`, `each_cons` and `each_slice`. Fixed: `unshift`, new Arrays, unmarshal and `flatten!` no longer release unset
  slots (a crash under the verifier). Stack objects are exempt from the check, as they are never freed by count, and the
  C backend's `--rc-counts` output now compiles.
