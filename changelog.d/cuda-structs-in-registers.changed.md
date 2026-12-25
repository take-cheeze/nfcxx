- CUDA: small structs of device code stay in registers in many more cases (memcpy, unions, struct parameters that are
  indexed or copied, addresses chosen by a condition), and `__forceinline__` is honoured. InstantGS trains about 15 times
  faster: 2.8 s instead of 42.9 s on playroom (nvcc: 1.6 s).
