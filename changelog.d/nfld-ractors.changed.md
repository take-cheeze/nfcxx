- nfld is built with the runtime's worker threads on Linux, and uses `ThreadRactor`s where forked processes could not serve: the
  RISC-V relaxation of each object runs on a thread (a static C++ link: 321 ms to 262 ms on 4 processors), and the merge
  of strings sends nothing back through a pipe (a debug link: 4% less time). `--perf` prints the time of each stage.
