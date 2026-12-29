- The C++ borrow checker is on by default for C++ sources, as `-fborrowck=warn`: a lifetime error is printed as a warning and the
  build goes on. `-fno-borrowck` or `NFCXX_BORROWCK=0` turn it off. A slow check that ran under CRuby names the native build.
