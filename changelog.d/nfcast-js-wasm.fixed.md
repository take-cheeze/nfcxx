- nfcast-js: a string that grows past the length limit is a RangeError in `concat`, `replace` and `replaceAll` with a
  string pattern too, and the limit is 2^27 characters with 32-bit pointers, where WebAssembly ran out of memory first.
  The WebAssembly build's interpreter loop is a plain `switch`.
