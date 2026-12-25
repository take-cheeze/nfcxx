Path B with `-fopenmp` compiles directives written as C++ attributes, `[[omp::directive(parallel for)]]` and `[[omp::sequence(...)]]`. They were ignored
with a warning before, so such a program ran without its threads.
