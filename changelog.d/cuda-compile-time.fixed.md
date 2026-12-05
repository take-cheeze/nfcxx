- CUDA device compiles are much faster: the IR passes drop the functions no kernel reaches before they run (llama.cpp's
  `mmq-instance-q4_0.cu`: 35 minutes to under 5), the scalar replacement runs on forked workers
  (`NFCXX_IR_OPT_JOBS`, default 4), and a file's ptxas module groups run in parallel again (`NFCXX_PTXAS_JOBS`,
  default 4). A full llama.cpp CUDA build takes about half as long.
