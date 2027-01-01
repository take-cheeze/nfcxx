- macOS: an exception thrown in a shared library that nfcxx built (the C backend's exception handling, as the host code of
  a `.cu` file has) is caught by the handlers of a program the system's compiler built; it ended in `terminate`.
