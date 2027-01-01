- `NFCXX_BORROWCK_NOTES=1` no longer stops the borrow check when the compile runs as its compiled helper: the check asked
  for `File.identical?`, which that build does not have, and ended with an error that the build then ignored.
