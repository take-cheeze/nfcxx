- mrbbc: a call of a program method without keywords or a splat passes the caller's registers `R[a] .. R[a+n]` as the
  argument vector, as mruby's VM does, instead of copying them into a vector of its own (a self call puts self in `R[a]`
  first). The Wio Terminal world is about 105 KB smaller, and each frame loses its call vectors.
