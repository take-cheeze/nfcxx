- CUDA: a struct of which a part is copied is cut into words, no longer into bytes, and an expression that depends only on the low bits
  of a loop's counter (`(j >> 1) & 1` of a `j` that goes by 16) is a constant. InstantGS's forward pass takes 333 ms of a training instead of
  425 (nvcc: 308), and the playroom scene trains in 1.93 s instead of 2.01 (nvcc: 1.58).
