- stdpar: a kernel inlines what it calls whatever its size, so a large functor is not reloaded from memory at every use
  (OpenFOAM matrix-vector product 11% faster); `NFCXX_CUDA_CHECKS=0` turns the device checks off.
