- OpenMP on Path B: a `declare reduction` for a base class, used for an object of a derived one, worked on the wrong part of the object and left the rest of
  the thread's copy unset. `device` and `if` on `target` reach libgomp (`OMP_TARGET_OFFLOAD=mandatory`). A task with `default(shared)` does not need
  the copy constructor of a class.
