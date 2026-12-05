- CUDA: with `NFCXX_SM` unset, device code is built for the machine's GPU (from `nvidia-smi`, as nvcc's `-arch=native`;
  `120a` on a 12.0 device) instead of sm_75, which newer GPUs cannot load. Without a GPU, or with `NFCXX_SM_DETECT=0`,
  the default stays 75.
