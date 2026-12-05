- CUDA: llama.cpp's flash attention tile kernel for a head size of 256 compiles (it was refused at 2.66M PTX lines): a
  helper every call of which was inlined is no longer emitted beside the copies, and a big helper called twice stays a
  call.
