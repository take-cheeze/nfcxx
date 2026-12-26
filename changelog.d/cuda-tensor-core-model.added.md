- `lib/cuda/nfcxx_tensor_core.h`: a bit-accurate model of the tensor cores' inner product (`mma`) on Blackwell for f16, bf16, tf32,
  e5m2 and e4m3 inputs, after Khattak and Mikaitis (doi:10.1145/3830409). `tests/cuda/mma` compares it with the GPU.
