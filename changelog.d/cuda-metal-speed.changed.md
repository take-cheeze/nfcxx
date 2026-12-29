- `NFCXX_CUDA_TARGET=metal`: the device reports 32 multiprocessors in place of 1, so a kernel that launches as many blocks
  as the device holds runs on more of the GPU (InstantGS's training of playroom: 66 s to 11.7 s). `NFCXX_METAL_PROFILE=1`
  writes each kernel's launches and GPU time.
