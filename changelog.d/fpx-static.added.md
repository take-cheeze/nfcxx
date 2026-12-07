- `tools/fpx-static` (arXiv:2612.06994): a static analysis that scores each FP32 SASS instruction's NaN and infinity
  probability (instruction-level and data-flow) and picks the floating-point exception checks for `fpx_detector.so`,
  a GPU-FPX-style NVBit 1.8.2 tool. Reproduces Table I and the Z3 proofs. Finds that the paper's FFMA NaN formula
  counts one case twice, and gives closed forms for omega_FADD and omega_FMUL. Traces the paper's missed MUFU
  infinity to the hardware's flush of subnormal operands (`--mufu-ftz`). Tables IV-VI for the 19 programs on sm_120:
  under ILA and DFG every source line where an exception originates is still reported.
  `tests/fpx-static/run.sh`, `docs/notes/fpx-static.md`.
