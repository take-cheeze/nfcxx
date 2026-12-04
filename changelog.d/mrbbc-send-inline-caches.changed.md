- mrbbc's lowered code reads `@ivar`s through its inline cache without a call on a hit, caches the method each send site
  finds, and computes `==`, `!=`, `&`, `|`, `^` and `>>` of small Integers inline; optcarrot's native run goes from about
  30 to about 40-50 frames per second (checksum 59662).
