- CUDA device code: a function that returned an aggregate of zeros (`return {0, false};`) returned what the block's
  shared memory held. The value's static object was taken for a `__shared__` variable, which nothing zeroes; it is now a
  constant. [gpucc](https://github.com/kklemon/gpucc) built this way evaluated some `#if` lines at random.
