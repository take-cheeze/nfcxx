- CUDA device code: `pow` on doubles (whole powers correctly rounded, the others within one unit in the last place), and
  constant tables with addresses in them (`static const char *names[] = {"rax", ...}`, tables of structs with a string).
- CUB on the host: `DeviceScan::ExclusiveScan` with the program's own operator.
- [gpucc](https://github.com/kklemon/gpucc), a C compiler written as CUDA kernels, builds unmodified and passes its three
  test suites on an RTX 5050.
