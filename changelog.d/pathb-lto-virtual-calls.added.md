- `-flto` on Path B: a virtual call for which the program has one small target is called directly, behind a test of the loaded
  pointer, and can be inlined (a loop of such calls runs 39% faster). `NFCXX_LTO_DEVIRT=0` turns it off.
