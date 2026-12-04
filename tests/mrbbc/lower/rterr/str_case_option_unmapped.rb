# a non-ASCII character whose case mapping is not lowered stops the program instead of being left unchanged
"\u00c9COLE".downcase(:turkic)
