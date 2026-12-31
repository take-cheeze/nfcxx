- pathb-cg `-V`: a loop that stores a 32-bit value as 8 bytes (or reads it where a 64-bit one is wanted), after the
  optimizer took the extension without a sign away, stored the 32-bit lanes two to an element; the lanes are widened
  now. Found by the random loops from seed 7000 on (7052, 7072 and 7116), which run in the test now; the floor of the
  loops that are mostly left alone is 12 vector stores, since some seeds have 14.
