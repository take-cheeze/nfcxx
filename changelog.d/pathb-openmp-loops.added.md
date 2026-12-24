- OpenMP on Path B: loops whose step is a sum, a call or a volatile variable; class iterators whose first value has a destructor; `ordered(n)` with
  `collapse`, for up to 64 loops; `ordered doacross(source:)` and `doacross(sink: omp_cur_iteration - 1)` (`docs/notes/pathb-openmp.md`).
