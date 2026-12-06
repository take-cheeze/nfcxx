- CUDA device code: a `half2` is one 32-bit value, and `__hadd2`, `__hsub2`, `__hmul2`, the new `__hfma2`, their
  operators, `make_half2` and `__float22half2_rn` are the packed f16x2 instructions (`add.f16x2`, `mul.f16x2`,
  `fma.rn.f16x2`, `cvt.rn.f16x2.f32`), where each lane was converted to float and back. llama.cpp's `flash_attn_tile`
  kernel for a head size of 256 (2 columns) is 10.4K SASS instructions, from 23.8K.
