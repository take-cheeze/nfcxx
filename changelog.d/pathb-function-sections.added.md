- Path B: `-ffunction-sections` and `-fdata-sections` (nfcc and nfcxx) give each function and object a section of its own, with its
  jump table and exception table, so `-Wl,--gc-sections` drops the dead ones. They were accepted and ignored before. nfcc also
  accepts `-pedantic` (a warning option); `-pedantic-errors` is still refused.
