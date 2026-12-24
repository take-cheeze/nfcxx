- OpenMP on Path B: a loop over a class iterator with `i = i - 12 + 2` took steps of -14; the loop variable had its old value after `omp loop`;
  `omp loop` without `bind` in `omp master` waited forever.
