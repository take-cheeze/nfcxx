- Path B: a class assigned through a reference cast from a scalar (`reinterpret_cast<V &>(f[i]) = v` with `float f[]`) was
  stored as one scalar, or refused by the code generator; it is copied now.
