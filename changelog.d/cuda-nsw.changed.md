- CUDA device code: signed `int`-or-wider `+ - *` are marked in the IR as not overflowing (`nadd nsub nmul`, as C++ and
  nvcc assume; `NFCXX_CUDA_NSW=0` keeps them wrapping), and the PTX emitter computes the element addresses they index in
  64 bits: `(r + c) * nb11` rows are one 64-bit add each off a shared base, constants are load offsets.
  flash_attn_ext_vec's main loop: 492 to 450 SASS instructions (nvcc 444). The emitter's index fold now takes only marked
  sums and unsigned sums a thread-index range keeps below 2^31, and its facts are checked against the unrolled copies'
  new register values.
