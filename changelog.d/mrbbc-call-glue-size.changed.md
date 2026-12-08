- mrbbc: compiled methods share one unwind exit, enter and bind in one call, and lower `R[a] OP R[a+1]`, GETIDX, HASH,
  ARRAY and a block site's break check to one runtime call each, which shrinks the code of every method.
