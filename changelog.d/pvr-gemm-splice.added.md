- `tools/pvr-probe/cl_gemm` (`make -C tools/pvr-probe cl`): int8 GEMM throughput through OpenCL, four ways of multiplying the bytes, checked
  against the CPU. On the A733 (closed driver) the float-converting kernel reaches 10.4 G MAC/s, 87% of the 8-bit ceiling.
- `tools/pvr-probe/gemm_splice.py` puts a GEMM body compiled by Mesa's PowerVR compiler (`pco-cs/examples/gemm_i8.comp`) into `cl_gemm`'s
  closed-driver kernel; it runs exactly on the A733, at 3.5 G MAC/s (a third of the closed compiler's). `usc-splice scan` finds programs in
  a binary; `pco-cs/build.sh` also builds with Mesa 26.3 and nix. See section D10 of `docs/notes/pvr-probe.md`.
