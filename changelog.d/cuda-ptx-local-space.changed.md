- CUDA device code: the PTX emitter accesses a function's frame with `ld.local`/`st.local` (ptxas's `LDL`/`STL`) instead
  of generic loads and stores, and keeps 2-byte objects (the temporaries of the half arithmetic) in registers when they
  are copied whole. llama.cpp's `flash_attn_tile` kernel for a head size of 256 (2 columns) is 23.8K SASS instructions,
  from 27.2K.
