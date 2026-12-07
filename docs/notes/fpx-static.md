# Probability-based selection of floating-point exception checks on NVIDIA GPUs

`tools/fpx-static` reproduces and implements arXiv:2612.06994 (Gul, Pai, "A Probability-Based Static Analysis to
Lower Overhead in Floating-Point Exception Detection in NVIDIA GPUs", SC26 workshops). The paper scores each FP32
SASS instruction's chance of producing NaN or infinity from IEEE 754 bit-pattern probabilities, and has GPU-FPX
(an NVBit tool) check only the instructions that score above a threshold. The paper links its implementation as
pyxis-roc/nixnan, which does not exist. The nixnan detector is public as parfloat/nixnan, but none of its 28
branches (checked 2026-12-07) has the static analysis, and its detector reads only a kernel whitelist, not
per-instruction decisions. Everything here was therefore written from the paper. Regression:
`tests/fpx-static/run.sh`.

    cd tools/fpx-static
    python3 -m fpxstatic table1                         # Table I
    python3 -m fpxstatic analyze PROG --mode dfg -o f.tsv   # per-instruction checks: fpx | ila | dfg
    python3 -m fpxstatic counts PROG...                 # Table IV (checks per mode), static
    python3 -m fpxstatic overflow [-n N]                # omega by sampling (numpy)
    python3 -m fpxstatic verify                         # Section III-E proofs (z3-solver)
    detector/build.sh                                   # fpx_detector.so, an NVBit 1.8.2 tool
    FPX_FLAGS=f.tsv LD_PRELOAD=build/fpx/detector/fpx_detector.so PROG
    bench/fetch.sh && bench/build.sh && python3 bench/gen_parboil.py
    python3 bench/run.py && python3 bench/coverage.py   # Tables IV-VI, dynamic (RODINIA_DATA for 4 programs)

`PROG` is a CUDA executable or cubin (read with `cuobjdump -sass`) or a saved `cuobjdump`/`nvdisasm` listing. The
analysis is plain Python 3. Only `overflow` needs numpy and only `verify` needs z3; a venv with both is
`python3 -m venv build/fpx/venv && build/fpx/venv/bin/pip install numpy z3-solver`.

## Pieces

- `fpxstatic/model.py`: the distributions and formulas. A value is `Dist(nan, pinf, ninf, pzero, nzero, neg, psub,
  nsub)`. The paper's 4-tuple (alpha, beta+, beta-, gamma0) is the first five fields, and the extra fields are
  needed by MUFU.RSQ (eqs. 17-19) and by the FTZ extension below. `fadd`, `fmul`, `ffma` and `mufu` are eqs. (1)-(19),
  which are the same as (23)-(31) once operand distributions are substituted. D_base is the exact uniform-bit-pattern
  distribution, and the paper's eq. (20) is that distribution rounded. The omega values are the paper's (Table I/II).
- `fpxstatic/sass.py`: functions, instructions, operands (`-`, `|..|`, `.reuse`, immediates including `+INF` and
  `+QNAN`, constant banks, uniform registers) and basic blocks. A block starts at offset 0, at a branch, BSSY or CALL
  target, and after any control transfer (BRA, EXIT, RET, CALL, BSYNC, WARPSYNC, ...). The `BRA self` + NOP padding
  is dropped. Offsets are the same numbers NVBit's `Instr::getOffset()` returns.
- `fpxstatic/analysis.py`: `fpx` (all checks on every instruction GPU-FPX checks), `ila` (Section IV) and `dfg`
  (Section V, Algorithm 1). Thresholds default to the paper's tau_NaN = 5e-3 and tau_INF = 1e-3.
- `fpxstatic/overflow.py`: omega by sampling (Section III-E, N = 500,000), and closed forms for FADD and FMUL.
- `fpxstatic/verify_z3.py`: the Section III-E proofs.
- `detector/`: `fpx_detector.so`, a GPU-FPX-style detector on NVBit 1.8.2 (derived from NVBit's `record_reg_vals`
  tool, BSD-3). It checks the destination register after the instruction for NaN, INF and subnormals, as GPU-FPX
  does, and keeps a device-side table so each (site, exception) pair is sent once. The analysis's flags file
  (`FPX_FLAGS`) picks the checks per instruction. GPU-FPX itself ships as patches against NVBit 1.5.5's tools, and
  those patches do not apply to 1.8.2, which is needed for sm_120. That is why this is a reimplementation rather
  than a patched GPU-FPX.
- `bench/`: fetch and build the paper's 19 programs (Table III) for the local GPU, and `run.py` for Tables IV-VI.

## Where the port departs from the paper

- **MOV32I.** sm_70+ SASS has no MOV32I; a literal move is `MOV Rd, imm` or `IMAD.MOV.U32 Rd, RZ, RZ, imm`. Both are
  treated as MOV32I-INIT when the bit pattern is finite. A `MOV R, 0x7f800000` (+inf) is not safe.
- **Immediates.** Immediate operands of an FP instruction (`FMUL R7, R1, 0.5`) are known constants, as is RZ. Both
  ILA and DFG use this, since it is instruction-local. The paper's FMUL32I/FADD32I opcodes do not exist on sm_120;
  the immediate sits in the FMUL/FADD encoding.
- **Operand modifiers.** `-R` swaps the signs and `|R|` folds them (the paper mentions the FABS case).
- **`.SAT`.** `.SAT` results cannot be NaN or inf (NaN saturates to +0), so they score 0.
- **Other instructions.** FMNMX, FSEL and FSET are not modelled. ILA and DFG skip them ("FSET is skipped entirely"),
  and DFG treats their result as D_base. FP64 instructions keep every check.
- **Predicated writes.** In DFG, a predicated write keeps the elementwise maximum of the old and new distributions.
  A predicated literal move only stays safe if the register already was.
- **DIV0.** The DIV0 check is on MUFU.RCP/RSQ, as in the paper. The detector checks the source operand for +-0
  before the instruction. That makes the paper's Table V categories come out: in histo, the subnormal operand of
  MUFU.RSQ gives INF, not DIV0.

## Results

### Formulas (Table I, Section III-E): reproduced

`table1` prints all 18 entries of Table I to the paper's digits. The only adjustment is omega_FADD = 4.04e-5, which
is the value Table II states; Table I's 4.040092e-5 is that plus the beta terms. The Z3 proofs come out as the paper
reports: FADD, FMUL and FFMA (NaN, +inf, -inf with the overflow term), MUFU.RCP NaN and MUFU.RSQ are proved in RNE,
RTZ, RTP and RTN. MUFU.RCP's infinity claims fail, with a subnormal x such as 8.97e-44 (RNE/RTP for +inf,
RNE/RTN for -inf).

`tests/fpx-static/check.py` also tests the formulas against exact enumeration. It draws operands from 200 random
distributions over NaN, +-inf, +-0 and finite values, and does the operations in float32. FADD, FMUL, MUFU.RCP and
MUFU.RSQ match exactly, and so do FFMA's +-inf. **FFMA's NaN formula (eqs. 11, 29) is not exact.** It adds P(E_0inf)
to the inclusion-exclusion over the three NaN operands without removing the overlap "0 x inf and W is NaN", so it
counts that case twice. The paper's value is the exact one plus P(E_0inf) * alpha_W; the check holds to 1e-9 on all
200 trials. The error is conservative and tiny for D_base (under 2e-12). The implementation keeps the paper's
formula.

### Overflow rates (omega)

| | paper (N = 500k) | resampled N = 500k | N = 200M / 400M | closed form |
| --- | --- | --- | --- | --- |
| FADD | 4.04e-5 | 3.23e-5 (16 hits) | 3.20e-5, 3.04e-5 | 3.0757e-5 |
| FMUL | 1.2610e-1 | 1.2672e-1 | 1.2625e-1 | 1.2621e-1 |
| FFMA | 1.2561e-1 | 1.2663e-1 | 1.2626e-1 | |

The closed forms answer the paper's Section VII question for two of the three opcodes. Finite operands have their
exponent field uniform on 0..254.

- **FADD** overflows only for same-sign operands with exponent fields 254 and 254-k. The probability is 1 for k = 0
  and 1.5 * 2^-k for k >= 1, so omega = 1/2 * 4 / 255^2.
- **FMUL** overflows for every pair with e1 + e2 >= 382 (8128 pairs). At e1 + e2 = 381 (128 pairs) it overflows with
  probability 2 - 2 ln 2.

The paper's FADD rate comes from about 20 hits in 500k samples and is about 30% high. That changes no decision at
the paper's tau_INF.

### Static check counts (Table IV) on sm_120

The paper measured a Quadro P5000 (sm_61, CUDA 12.9). Here it is an RTX 5050 (sm_120) with CUDA 13.5, `-O3
-lineinfo`, native SASS only. The SASS is different code, so only the pattern carries over. Built by
`bench/build.sh`, counted by `python3 -m fpxstatic counts`:

| program | NaN fpx/ila/dfg | INF fpx/ila/dfg | DIV0 | paper NaN | paper INF |
| --- | --- | --- | --- | --- | --- |
| LPS | 18/15/18 | 18/3/3 | 0 | 18/15/18 | 18/0/3 |
| cutcp | 83/67/75 | 83/69/75 | 8 | 324/324/142 | 324/267/160 |
| sgemm | 64/64/64 | 64/64/64 | 0 | 160/160/90 | 160/160/102 |
| histo | 74/56/62 | 74/40/41 | 8 | 71/64/56 | 71/37/38 |
| LU | 23/18/18 | 23/18/18 | 3 | 23/21/17 | 23/18/18 |
| 2DConv | 9/8/8 | 9/9/9 | 0 | 9/9/8 | 9/9/9 |
| 3DConv | 15/14/14 | 15/15/15 | 0 | 15/15/14 | 15/15/15 |
| ATAX | 44/44/44 | 44/44/44 | 0 | 58/58/34 | 58/58/45 |
| BICG | 44/44/44 | 44/44/44 | 0 | 58/58/44 | 58/58/58 |
| FDTD-2D | 8/8/8 | 8/3/3 | 0 | 8/8/8 | 8/3/3 |
| GEMVER | 64/64/64 | 64/62/63 | 0 | 120/120/49 | 120/118/119 |
| GRAMSCHM | 95/84/87 | 95/86/87 | 5 | 51/49/17 | 51/42/47 |
| mvt | 44/44/44 | 44/44/44 | 0 | 58/58/44 | 58/58/58 |
| SYR2K | 41/41/41 | 41/33/41 | 0 | 41/41/24 | 41/33/41 |
| hotspot3D | 81/81/81 | 81/81/81 | 0 | 51/51/51 | 51/27/51 |
| backprop | 5/5/5 | 5/1/1 | 0 | 21/17/11 | 21/13/13 |
| hotspot | 51/31/37 | 51/31/36 | 10 | 51/42/35 | 51/31/40 |
| heartwall | 673/559/562 | 673/267/268 | 72 | 485/422/161 | 485/180/181 |
| myocyte | 4694/3149/3316 | 4694/3213/3383 | 157 | 3827/3454/2488 | 3827/2462/2837 |

- **FDTD-2D matches exactly** in all six columns. LPS's NaN row, SYR2K's INF row and 2DConv/3DConv's INF rows match
  too.
- **ILA** behaves as the paper describes. FADD loses its INF check (P_INF = 4.04e-5). FFMA and FMUL keep both checks.
  FMUL or FADD by an immediate loses its NaN check (alpha = 3.9e-3 < 5e-3). MUFU.RCP keeps only DIV0, and MUFU.RSQ
  keeps NaN and DIV0.
- **DFG puts INF checks back.** DFG has more INF checks than ILA where an FADD adds FMUL/FFMA results: omega_FMUL/2
  per operand makes its P_INF about 0.13. The paper sees the same in SYR2K, hotspot3D, myocyte and hotspot.
- **The paper's DFG drops more NaN checks than this one.** On sm_120, DFG's NaN count is at or above ILA's: it never
  goes below ILA. The paper's DFG drops NaN checks far below ILA (cutcp 324 -> 142, sgemm 160 -> 90). Algorithm 1
  as written does the opposite on summation chains, because every D_base operand adds about 3.9e-3 to alpha. The
  first FADD of two loads is at 7.8e-3. The next FADD in the chain is at 1.17e-2, and so on. A scaling FMUL by a
  constant then needs a NaN check (2.3e-2) that ILA skips (3.9e-3). LPS shows this and its row agrees with the paper
  (18/15/18). The paper's large NaN reductions would need many FP instructions whose operands are all safe or only
  one D_base deep. sm_120's code (constants folded into immediates, loads feeding FFMA chains) has few of them.
  Without nixnan this cannot be pinned down further.

### The missed exceptions (Section VII): cause found, fixed as an option

The paper misses one INF exception, in histo at a MUFU.RSQ. It attributes the miss to "a very small finite MUFU
operand producing infinity". `tests/fpx-static/mufu_subnormal.cu` measures what the hardware does. Bare MUFU.RCP
and MUFU.RSQ (`rcp.approx.ftz`, `rsqrt.approx.ftz`) flush a subnormal operand to a zero of the same sign and return
+-inf. On the RTX 5050, 11 of 24 nonzero-input cases give inf. The non-ftz PTX forms add an `FMUL 16777216` rescale
for RSQ, but `rcp.approx.f32` still returns inf.

Under D_base the subnormal mass is 2 * (2^23 - 1) / 2^32, about 3.9e-3. Counting it, MUFU.RCP/RSQ's P_INF rises from
4.7e-10 to 3.9e-3, above tau_INF = 1e-3. `--mufu-ftz` (`mufu(..., ftz=True)`) models the flush. With it, histo's two
MUFU.RSQ keep their INF check under ILA and DFG, which is exactly the missed case. `exceptions.cu` reproduces the
miss in miniature: rsqrt(1e-40) is INF under all checks, is not seen by ILA or DFG, and is seen again with
`--mufu-ftz`. The cost is more INF checks: cutcp 69 -> 77, histo 40 -> 47, myocyte 3213 -> 3368 under ILA. The
paper's default (off) is kept.

### Exceptions found and run time (Tables V, VI)

`bench/run.py` runs each program with no tool (plain), under `fpx_detector.so` with every check (FPX, GPU-FPX's
default) and with ILA's and DFG's checks, three times each, on the RTX 5050 with NVBit 1.8.2. `bench/coverage.py`
counts the FP32 exceptions found per source line and kind, as GPU-FPX and the paper's Table V do. NVBit 1.8.2's
`nvbit_get_line_info` returns false for these CUDA 13.5 cubins, so lines come from `nvdisasm -gi` offline
(`fpxstatic/lines.py`).

Inputs: PolyBench, LPS and backprop generate their own. hotspot, hotspot3D, heartwall and myocyte use Rodinia 3.1's
data, from the Dropbox mirror the yuhc/gpu-rodinia README gives (SHA-256 b90994d5... as published there). Parboil's
datasets are behind a form and not mirrored, so cutcp, sgemm and histo run on synthetic inputs in Parboil's formats
(`bench/gen_parboil.py`: a 40 A water box, 1024^3 sgemm, a 996x1040 image into 4096x256 bins).

**Exceptions (FP32, source lines with at least one exception, NaN/INF/SUB/DIV0 as FPX/ILA/DFG):**

| program | NaN | INF | SUB | DIV0 | lines covered (ILA/DFG) | paper NaN / INF / SUB / DIV0 |
| --- | --- | --- | --- | --- | --- | --- |
| LU | 3/3/3 | 1/0/0 | 0 | 1/1/1 | 3/3 of 3 | 2/2/2, 1/1/1, 1/1/1, 1/1/1 |
| GRAMSCHM | 7/6/6 | 2/0/0 | 0 | 2/2/2 | 6/6 of 7 | none |
| myocyte | 5/4/4 | 3/3/3 | 5/5/5 | 1/1/1 | 5/5 of 5 | 0, 1/1/1, 1/1/1, 2/2/1 |
| the other 16 | 0 | 0 | 0 | 0 | | cutcp, histo, FDTD-2D have some |

- **Every source line where an exception originates is still reported under ILA and DFG.** The INF that ILA and DFG
  "miss" in LU and GRAMSCHM is a MUFU.RCP/RSQ of zero, and that same instruction reports it as DIV0. These are the
  paper's LU and myocyte cases: "ILA correctly detects the DIV0 exceptions at MUFU.RCP".
- **The one missed line only propagates a NaN.** It is GRAMSCHM line 138, `@P0 FADD.FTZ R2, R0, 1` in `sqrtf`'s
  slow path, which adds 1 to an operand that is already NaN. ILA and DFG skip that check because an FADD with one
  constant operand has alpha = 3.9e-3 < tau_NaN. The NaN is found upstream at line 134.
- **Per instruction rather than per line,** ILA finds 41 of 42 GRAMSCHM sites, 9 of 9 LU sites and 368 of 450
  myocyte sites; DFG finds 41, 9 and 382. The myocyte sites that are missed sit on lines that are still reported.
- **Which programs raise exceptions differs from the paper.** FDTD-2D raises none here, while the paper reports
  NaN 3 and INF 3. GRAMSCHM raises some here and none in the paper. cutcp and histo raise none on the synthetic
  inputs. The SASS and the PolyBench version differ, and the paper does not give its input sizes.
- `MUFU.RSQ R3, -QNAN` (LU) is how nvcc makes a NaN constant. It reports NaN in every mode, a false positive the
  detector inherits from GPU-FPX.

**Run time, seconds, mean of 3.** FPX, ILA and DFG were measured in one session. The "no SUB" runs are a second
session with `FPX_SUB=0`: ILA and DFG keep no subnormal check where they have no other check, so a skipped
instruction gets no call at all. That session's FPX time is given with them, because the machine was slower in it.

| program | plain | FPX | ILA | DFG | FPX (2nd) | ILA, no SUB | DFG, no SUB |
| --- | --- | --- | --- | --- | --- | --- | --- |
| LPS | 0.495 | 0.678 | 0.705 | 0.698 | 0.706 | 0.687 | 0.683 |
| cutcp | 0.453 | 3.722 | 3.721 | 3.723 | 4.264 | 4.586 | 4.434 |
| sgemm | 0.545 | 1.107 | 1.098 | 1.107 | | | |
| histo | 0.385 | 1.218 | 1.194 | 1.205 | 1.688 | 1.677 | 1.459 |
| LU | 0.893 | 2.396 | 2.487 | 2.359 | 3.030 | 2.485 | 2.253 |
| 2DConv | 0.723 | 1.082 | 0.993 | 1.012 | | | |
| 3DConv | 0.534 | 0.916 | 0.921 | 0.912 | | | |
| ATAX | 0.467 | 1.095 | 1.043 | 1.091 | | | |
| BICG | 0.506 | 1.003 | 1.094 | 1.155 | | | |
| FDTD-2D | 3.700 | 9.350 | 7.832 | 8.838 | 10.652 | 8.349 | 7.682 |
| GEMVER | 0.632 | 1.374 | 1.409 | 1.370 | | | |
| GRAMSCHM | 91.928 | 145.845 | 142.099 | 150.957 | 141.882 | 138.943 | 131.409 |
| mvt | 0.522 | 1.057 | 1.052 | 1.054 | | | |
| SYR2K | 1.412 | 3.082 | 3.097 | 3.078 | 3.854 | 3.723 | 3.600 |
| hotspot3D | 1.419 | 2.218 | 2.172 | 2.193 | | | |
| backprop | 0.363 | 0.768 | 0.784 | 0.778 | | | |
| hotspot | 0.429 | 0.658 | 0.643 | 0.654 | | | |
| heartwall | 0.473 | 19.715 | 19.783 | 19.848 | 19.920 | 20.232 | 19.864 |
| myocyte | 0.700 | 42.855 | 42.855 | 42.871 | 43.231 | 42.530 | 42.172 |

The gains are as modest as the paper's, and for the reason it suspects: fixed NVBit costs dominate. heartwall and
myocyte spend about 20 s and 42 s instrumenting their many kernels, against 0.5-0.7 s plain, whatever the checks.
The differences between runs are about +-10% (FDTD-2D's FPX time: 9.35 s, then 10.65 s). Where kernel time
dominates and checks are dropped, the reduction is clear:

- FDTD-2D: 9.35 -> 7.83 s with ILA (INF checks 8 -> 3). Without SUB, 10.65 -> 7.68 s with DFG, which removes 41%
  of the instrumentation overhead over plain.
- GRAMSCHM: 141.9 -> 131.4 s with DFG without SUB, 22% of the overhead.
- LU: 3.03 -> 2.25 s with DFG without SUB.

With the paper's default (subnormal checks everywhere), a skipped instruction still costs a call, so only the work
inside the call is saved.

Debugging the first runs turned up a deadlock in the detector, now fixed: `nvbit_at_ctx_term` held the tool mutex
while waiting for the receiving thread, which took that mutex for each record of the final flush. Building the
benchmarks needed a few workarounds, all in `bench/build.sh`:

- sgemm's `io.cc` has no `return` in a `bool` function, which current g++ turns into a trap, so a patched copy is
  compiled.
- histo crashes in Parboil's timer library, so it gets the host timers and its sub-timers are compiled out
  (`bench/cutil/parboil_no_subtimers.h`).
- backprop's K&R C is compiled by gcc.
- `cudaThreadSynchronize` is mapped to `cudaDeviceSynchronize`.
- LPS gets a small `cutil.h` stand-in.

## Limits

- DFG works within a basic block, as the paper's does (Section V-H). Destination widths come from opcode suffixes
  (`.64`, `.128`, `.WIDE`, D-ops, MMA); an unknown multi-register write could leave a stale safe tag on its upper
  registers.
- Formulas for MUFU functions other than RCP and RSQ (EX2, LG2, SQRT, SIN, COS, TANH) are this port's own, from the
  IEEE special values of each function. EX2's overflow (x >= 128) is a counted rate, 121/255 of the positive finite
  mass.
- FP16/BF16 (HADD2, HFMA2) is not checked, as in GPU-FPX.
