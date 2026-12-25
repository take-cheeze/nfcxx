- Path B's OpenMP takes more forms of clauses: `allocate` on `parallel` and `taskgroup`, `linear(x: step(e), val)`, `nontemporal` and `aligned` on every
  `simd` directive, `firstprivate(__func__)`, `cancel, parallel`, objects of classes made in the arguments of `schedule`, very long directives, and
  attributes such as `[[likely]]` between a directive and its statement.
- With `-fopenmp` a `#pragma omp` line whose first word starts no directive is ignored with a warning, as with GCC, and `__has_attribute` takes a name
  with a namespace (`gnu::packed`).
