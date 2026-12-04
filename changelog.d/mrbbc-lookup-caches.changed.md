- mrbbc's runtime looks up instance variables, methods, constants and Hash keys through caches: an inline cache per
  `@ivar` site of the lowered code, direct-mapped tables keyed by the name's pointer for the other ivar and method lookups,
  a constant cache, and a hash index for Hashes of 16 keys or more. optcarrot's native run goes from about 4 to about 30
  frames per second (checksum 59662 as before).
