- nfcc, with AVX-512 BW and `-mprefer-vector-width=512`: a vectorized loop of bytes, halves or 32-bit integers that reads and writes
  elements in order (no reduction, gather or mask load or store) is built with 64-byte vectors, not 32-byte ones.
