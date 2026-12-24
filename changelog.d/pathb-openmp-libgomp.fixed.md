- OpenMP on Path B: wrong results found with GCC's libgomp tests. Task reductions work across functions and in loops one after the
  other; private copies of global arrays are used through constant addresses (`&g[2]`) and references too; `taskwait` and the like before
  a `return` with destructors to run, or before a declaration, no longer come too late; a variable that is `firstprivate` and `lastprivate` is copied once, and needs
  no default constructor; `depend(omp_all_memory)` with an iterator or next to other kinds; the last value of a `simd` loop's variable;
  `order(reproducible)`;
  a macro as the name of the directive (`#pragma omp F`); a loop that ends at `!=` with a step written `+= 1` or `-= 3 - 2`; a crash of the
  front end on `cancel` in a function with objects of classes; a task gets the value of a shared variable that it only reads, as with GCC.
