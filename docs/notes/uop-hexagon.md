# nfcuop on Hexagon: `render_hexagon` (HVX)

Step 1 of making nfcxx a code generator behind onnxsim for a VLIW DSP: an ONNX model that `Graph::from_onnx` reads (or any UOp
graph) becomes a freestanding C program for a Qualcomm Hexagon DSP whose integer loop nests run in HVX vectors. Hexagon was chosen
over the other VLIW DSPs (TI C7x, Cadence Xtensa, CEVA) because its compiler (upstream clang) and a simulator (qemu-hexagon) are
open and in CI already (`docs/notes/hexagon.md`), and because onnxsim's own work targets Hexagon devices (a Radxa Dragon Q8B,
SC8280XP, v68, and a Xiaomi 12S, SM8475, v69), with TVM and QNN numbers to compare with.

    nfcuop::CProgram p = nfcuop::render_hexagon({root});     // freestanding C, HVX vector loops where possible
    auto m = nfcuop::HexagonModule::build(p);                 // clang --target=hexagon -mv68 -mhvx, compiler-rt helpers, flatlink.rb
    std::vector<nfcuop::Array> out = m->run({{"x", arr}});    // under qemu-hexagon ($NFCUOP_HEXAGON_QEMU)

## What it renders

`render_hexagon` is `render_c` (`docs/notes/uop.md`, "C rendering") with a target: the same fusion, materialization and arena plan,
and these differences.

- **Freestanding.** Only `stdint.h`. The intermediates live in one static arena (`static uint8_t nfc_arena[N]`, 128-byte aligned), so
  the program allocates nothing and is not reentrant. Loop and index variables are `int32_t` (a node over 2^31 - 1 elements is refused).
  The loops are always the integer loops of the graph (`CProgram::dynamic` is false). The libm operations are refused (`Error`), except
  `Sqrt`, which calls compiler-rt's correctly rounded `__hexagon_sqrt`.
- **HVX vectors.** A loop nest is tried in vectors along its innermost output dimension when the node is `Int32` and that dimension has at
  least 32 elements. The vector loop takes 32 elements at a time (`int32_t j`, `j += 32`) and a scalar tail does the rest with the code
  `render_c` would write. Every load is classified along the lanes: one whose flat offset advances one element per lane is a vector
  load, one that does not move is a splat, and anything else (a transpose, a flip or a pad along the lanes, a reshape that folds other
  dimensions into the lane dimension) leaves the whole loop nest scalar. The operations with a vector form are `Neg Add Sub Mul Max And Or
  Xor Where`, `CmpLt CmpNe` (as masks, -1 or 0 per lane, consumed by `Where`, `And/Or/Xor` or a cast to `Int32`), and casts between
  `Int32` and `Bool` masks. A reduction over axes other than the innermost one keeps a vector accumulator: that is the matmul of the numpy
  layer (`A[m,k,1] * B[1,k,n]` summed over `k`), whose `A` operand is a splat and whose `B` row is a vector load:

        for (int32_t i0 = 0; i0 < 8; i0++) {
          int32_t j = 0;
          for (; j + 32 <= 128; j += 32) {
            nfc_vi32 vacc = nfc_vsplat(0);
            for (int32_t r1 = 0; r1 < 64; r1++)
              vacc = nfc_vadd(vacc, nfc_vmul(nfc_vsplat(in_0[(i0) * 64 + r1]), nfc_vld(&in_1[(r1) * 128 + j])));
            nfc_vst(&tmp0[(i0) * 128 + j], vacc);
          }
          for (; j < 128; j++) { ... the scalar reduction ... }
        }

  clang-18 compiles that `k` loop to a hardware loop (`loop0`) of `vmem` loads, the 32-bit multiply as `vmpyieo` + `vmpyie`, and `vadd`,
  several to a packet. The vectors are GCC vector extensions (`int32_t __attribute__((vector_size(128)))`), with unsigned lanes for `+ - *`
  so they wrap, and `Max` is `V6_vmaxw` on HVX. Instruction selection and VLIW packetization are clang's; nfcuop decides what is a vector.
- **Same bits.** Each lane computes what the scalar code computes: integer arithmetic wraps, and an `Int32` sum or maximum gives the same
  value in any order, so starting the accumulator from 0 or `INT32_MIN` and adding lane-wise is the interpreter's result.

`CProgram::target` is `"hexagon"`, `CProgram::vector_kernels` counts the vector loop nests, and their `kernel_names` end in `[hvx]`.

## Building and running (`HexagonModule`)

No Hexagon linker or libc exists here (`docs/notes/hexagon.md`, section 4), so `HexagonModule::build` does what `tests/hexagon/run.sh` does:

1. the program plus a harness (`_start` reads the inputs from stdin with raw syscalls, calls `nfcuop_run`, writes the outputs to stdout
   and exits with its status) is compiled by clang (`$NFCUOP_HEXAGON_CC`, default `clang`) with `--target=hexagon-unknown-linux-musl -mv68
   -mhvx -mhvx-length=128b -ffreestanding -fno-pic -G0 -O2 -fwrapv -ffp-contract=off` to assembly;
2. that assembly and `build/hexagon/rt.s` are assembled as one object. `rt.s` (`scripts/setup-hexagon-rt.sh`) is compiler-rt's Hexagon
   integer division and remainder, float and double division and square root (`compiler-rt/lib/builtins/hexagon` at llvmorg-18.1.3,
   preprocessed for v68, each file's assembler macros purged after it). Hexagon has no divide instruction, so any division in the
   program calls these, and the scalar index arithmetic of a reshape divides by constants;
3. `tests/hexagon/flatlink.rb` links the object into a Linux user-mode executable. The program needed relocation forms flatlink did not
   have (`R_HEX_11_X` on `memX(Rs+##u32)` loads and stores, `R_HEX_6_X` on `memX(Ru<<#u2+##u32) = Rt` and `add(Rs,add(Ru,##s6))`, `R_HEX_8_X`
   on `combine` and on `add|sub|and|or(##u32,asl|lsr(Rx,#u5))`); each field layout was taken from llvm-mc encodings of every low bit,
   and the oracle copy (`tests/mruby/oracle/flatlink.rb`) has the same rules.

`run(feeds)` runs it under `$NFCUOP_HEXAGON_QEMU`. `NFCUOP_HEXAGON_KEEP=1` keeps the build directory (printed on stderr).

## Checks (`tests/uop/test_hexagon.cpp`)

- Structure: which loop nests are vectors (an elementwise chain with a broadcast operand, rows read twice, a matmul's reduction,
  a reshape that keeps the last dimension) and which are not (a transpose, a flip or pad along the lanes, fewer than 32 lanes, `Float32`,
  a `Bool` result, a reduction along the lanes, a reshape into the lane dimension); the static arena; the libm refusals.
- On the host: the Hexagon source compiled with `cc` through `CModule` (the vectors are generic), compared with the interpreter bit for
  bit: 120 random `Int32` graphs over a `[3,4,70]` input (two vectors and a tail of 6 per row; 173 of their 264 loop nests are vectors)
  on inputs that include `INT32_MIN`, `INT32_MAX` and -1, matmuls (`[5,40] @ [40,70]`, then `@ [70,33]`, and a relu of one, sharing the
  product), the numpy layer's `relu(x @ w + bias)`, and scalar `float`, `double`, `int64` and `int32` division, remainder, square root and
  casts. 802 checks, all pass (host g++ with ASan and UBSan, `UOP_HOST=1 UOP_ONLY=test_hexagon tests/uop/run.sh`).
- For Hexagon, when clang has the target and `rt.s` exists: every batch is built by `HexagonModule`, and the assembly of each one with
  vector loop nests holds HVX loads and `.w` lane arithmetic. With `NFCUOP_HEXAGON_QEMU` set, each program also runs under
  qemu-hexagon and is compared with the interpreter. Run here (clang-18, qemu-hexagon 8.2.2): 13 programs, 9 of them tiled by
  `scripts/uopgen`, 6022 checks, all pass. CI runs it with clang-19 (`uop-hexagon` in `.github/workflows/hexagon.yml`); clang-19 needed
  two more relocation forms in flatlink.rb (`R_HEX_8_X` on a duplex `Rx = add(Rx,##)`, `R_HEX_6_X` on an absolute-set store `memw(Re=##) = Rt`); with them, all 13 programs also pass here with clang-19 under qemu.
- Packet counts under qemu, against scalar code and with tiling: `docs/notes/uop-hexagon-measure.md`.

## Not done (next steps)

- **Float32 in vectors.** HVX floating point is v68's qf32 (`V6_vadd_sf`, `vmpy_qf32`, conversions back to IEEE). qemu 8.2 does not decode
  it (a probe aborts in `decode_packet` at `-mv68`, `-mv69` and `-mv73`, while HVX integer code runs at `-mv68`), so a float vector form
  could only be checked on a device. qf32 is not IEEE: results would differ from the interpreter in the last bits and need a tolerance
  and a flag, the way `-fassociative-math` gates float vectorization in QBE. onnxsim's TVM Hexagon notes show the gain: LLVM converts
  between qf32 and IEEE around every operation, and a chain of qf32 operations with one conversion at the end halved a ConvTranspose.
- **int8: done in the core and the script generator; int16 and the operators not yet.** `DType::Int8` is in the interpreter and both C
  renderers (scalar code). `scripts/uopgen` renders an int8 matmul (`sum_k int32(a) * int32(b)` over int8 `a` and `b`) with `vrmpy`
  (`docs/notes/uop-kernel-script.md`, "int8 matmuls in vrmpy"). It takes 9,033 packets under qemu, against 35,550 for the same matmul in
  int32 HVX (`docs/notes/uop-hexagon-measure.md`). `render_hexagon` keeps int8 scalar. `hir` has QuantizeLinear, DequantizeLinear,
  MatMulInteger and QLinearMatMul (int8 only, `docs/notes/uop.md`), and MatMulInteger lowers to the form `vrmpy` takes, so an imported
  quantized matmul reaches it when its int8 operands are read from buffers. A MatMulInteger fed directly by a QuantizeLinear does not:
  the script fuses the quantization into the matmul's loop (it is used once), so the int8 operand is computed there, not loaded.
- **Tiling and layout.** `render_hexagon`'s matmul keeps one accumulator per 32 outputs. Register tiling (several accumulators,
  unroll-and-jam over `m`) exists in the script generator (`scripts/uopgen --tile=N`, `docs/notes/uop-kernel-script.md`), not yet in the
  library; an NHWC layout for convolutions is the next step. Packets executed under qemu, not time: `docs/notes/uop-hexagon-measure.md`.
- **A device.** A FastRPC skeleton for the Q8B or the 12S (the Hexagon SDK is on the Q8B), and a comparison with onnxsim's TVM and QNN
  numbers on the same models.
- **onnxsim.** An exporter on onnxsim's side (`nfcxx_export.py`, shaped like its `xnnpack_codegen`) that hands a simplified ModelProto to
  `Graph::from_onnx` and `render_hexagon`.
