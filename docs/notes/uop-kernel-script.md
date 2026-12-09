# nfcuop kernel generators as scripts (`render_script`, `scripts/uopgen`)

The C code generator of nfcuop (`render_c`, `render_hexagon`, `lib/uop/nfcuop_cgen.cpp`) is C++, so trying a change to the generated code
means rebuilding the library and relinking the program that uses it: 7 s for `nfcuop_cgen.cpp` alone at `-O2`, about 30 s with the
test flags (ASan and UBSan) and a relink. tinygrad keeps its code generator in Python and edits take effect on the next run; this is that
for nfcuop, in Ruby (the language of the repository's other tools: `flatlink.rb`, the Path B emitters, the mruby scripts). The graph goes
out as JSON, a Ruby script writes the C program, and the library compiles and runs it as before:

    nfcuop::CProgram p = nfcuop::render_script({root}, "scripts/uopgen/uopgen.rb", {"hexagon", {"--tile=4"}});
    auto m = nfcuop::CModule::compile(p);      // or HexagonModule::build(p) for target "hexagon"

The script renders a 300-line program in about 75 ms (most of it Ruby's start), so an edit to `scripts/uopgen/render.rb` reaches the next test run with no build.

## The interface

- `graph_json(roots)` (`nfcuop_cgen.hpp`): every node of the graph once, sources first, as
  `{"op": "ADD", "dtype": "int32", "shape": [2, 3], "arg": [...], "src": [indices]}`, with `"name"` for a `VAR` and `"value"` for a `CONST`,
  plus `"roots"` (node indices, in order) and `"inputs"` (the `VAR` names sorted: the order of `in` in `nfcuop_run`). A constant is exact: a
  decimal integer, or C's `%a` hexadecimal float (`"inf"`, `"-inf"`, `"nan"`). The op and dtype names are `name(Op)` and `name(DType)`.
- `render_script(roots, script, {target, args})` runs `script --target=<host|hexagon> args...` with the JSON on stdin. The interpreter
  follows the extension: `.rb` with `$NFCUOP_RUBY` (default `ruby`), `.py` with `$NFCUOP_PYTHON` (default `python3`), anything else as a
  command, so a generator can be written in any language. The script answers with `key value` lines (`kernels`, `vector_kernels`, `temporaries`, `arena_bytes`, and one
  `kernel <name>` per loop nest, in order), a line `source`, and the C source to the end. The source defines `nfcuop_run` with
  `render_c`'s static ABI; the library fills in `inputs` and `outputs` from the graph. An unknown header key, a missing `source` line or a
  non-zero exit status is an `Error`, which carries the script's stderr.
- The programs are static (the graph's sizes; no symbols at run time).
- In the numpy layer: `NFCUOP_KERNEL_SCRIPT=scripts/uopgen/uopgen.rb` makes the C back end (`ut::Session::Backend::C`) use the script
  for every static program, with the words of `NFCUOP_KERNEL_SCRIPT_ARGS` as more arguments. Programs with run-time sizes stay with
  `render_c`.

## `scripts/uopgen`

`graph.rb` reads the JSON, `render.rb` is the renderer, `targets/hvx.rb` the HVX target (below), `uopgen.rb` the command line (CRuby
3.x, standard library only):

    ruby scripts/uopgen/uopgen.rb --target=hexagon --tile=4 --c graph.json   # only the C source, to read it

`render.rb` is a port of `render_c` and `render_hexagon` for static programs: the same fusion, materialization, arena plan, helpers and
HVX vector forms (`docs/notes/uop.md`, "C rendering"; `docs/notes/uop-hexagon.md`). With no options it writes what the library writes,
byte for byte after the first line (a comment), which is the base an experiment starts from. One known difference: `render_c` gives an
intermediate whose dimension has an unknown symbolic meaning a `malloc` of its own even in a static program, and the script, which sees only
sizes, places every intermediate in the arena.

Options (experiments; none changes a value):

- `--validate`: check the program against the scalar one before writing it, and fail with the reasons
  (`docs/notes/uop-validate.md`); `--trace=FILE` also writes its instance traces for the Lean checker.
- `--tile=N` (Hexagon): register tiling of vector reductions. A vector reduction whose output has a row dimension with at least `N` elements
  above the lane dimension computes `N` rows at once, with one vector accumulator per row in one reduction loop, so the operand shared by
  the rows (the `B` row of a matmul) is loaded once for all of them. Leftover rows and the scalar tail are as before. The kernel name gets
  `[tile N]`.
- `--no-vector` (Hexagon): every loop nest scalar.
- `--prefetch` (Hexagon): `l2fetch` in the HVX loop nests (below).
- `--overlap=dma` (Hexagon): double-buffered copies of the streamed data (below).
- `--dma=udma` (Hexagon, v68+): the same copies on the user DMA engine (`dmstart`/`dmlink`/`dmwait`), with a model of the engine
  for the host and qemu (below). `--dma=shim` (the default) is the copy shim.
- `--vtcm[=MIN_BYTES]` (Hexagon): an operand that every outer iteration reads whole by vector loads (`B` of a matmul) is copied into
  the caller's VTCM once per kernel (below).
- `--auto` (Hexagon): the choice among those per kernel: the copies for a reduction, `l2fetch` for the rest, and `--vtcm`'s staging
  (below).

An int8 matmul is rendered with `vrmpy` without an option (below).

## The HVX target as data (`targets/hvx.rb`)

The vector forms the Hexagon renderer emits are a table, the first step of the plan in `docs/notes/npu-formalization.md`. Each form
is a UOp op at given dtypes, the C it is rendered as, and its meaning on one lane, in Ruby:

    Form.new("ADD", I, [I, I], "nfc_vadd(%0, %1)", ->(a, b) { WRAP[a + b] }),
    Form.new("CMPLT", B, [I, I], "nfc_vlt(%0, %1)", ->(a, b) { MASK[a < b] }),

A lane is an int32; a bool is a mask lane (-1 or 0). `render.rb` looks a node up by its op and dtypes, and a node with no form keeps its
loop nest scalar. The 18 forms are what `render_hexagon` emits, so the output is unchanged. The loads, stores and splats stay in
`render.rb`, because they depend on the index analysis, not on the op. The C definitions the forms call are in the same file
(`HVX::PRELUDE`).

`uopgen.rb --describe-target=hexagon` writes each form with its cases and a C program that computes them. The cases are the edge
values (0, ±1, ±2, 31 to 33, the 16-bit boundaries, `INT32_MIN`, `INT32_MAX`) against each other, then random values; 320 lanes per
operand. `target_forms` in `tests/uop/test_hexagon.cpp` checks each form twice:

- its Ruby semantics against the interpreter (`evaluate_array` on the same op);
- its C, compiled for the host and for Hexagon and run under qemu-hexagon, against the Ruby semantics.

So a new form is one line in the table, and a wrong C or a wrong semantics fails that test before any program uses the form.

## Prefetch (`--prefetch`)

The first step of the overlap plan in `docs/notes/transfer-compute-overlap.md`. In a vector loop nest:

- **Which data.** `render.rb` records every vector load and splat with its buffer and index expression, and evaluates the expressions
  at the corners of the loop ranges. That gives the range of elements each buffer is read at in one iteration of the outer loop.
- **Before the loops.** One `l2fetch` per buffer, for the first iteration's range.
- **At the top of each iteration.** One `l2fetch` per buffer whose range moves by the same step each iteration, for the next
  iteration's range. A buffer every row reads whole (the `B` of a matmul) is fetched once, before the loops.

`nfc_l2fetch(p, bytes)` fetches rows of 128 bytes (`__builtin_HEXAGON_Y5_l2fetch`). It is a hint: no value depends on it, so the
programs still equal the interpreter. Off Hexagon it does nothing, and under qemu it executes but has no effect, since qemu has no
cache. For a matmul `[8,64] @ [64,128]`:

    nfc_l2fetch(&in_0[0], 256);                 /* A row 0 */
    nfc_l2fetch(&in_1[0], 32768);               /* B, whole */
    for (int32_t i0 = 0; i0 < 8; i0++) {
      if (i0 + 1 <= 7) nfc_l2fetch(&in_0[0 + (i0 + 1) * 64], 256);   /* A row i0 + 1 */

What prefetching costs in packets is in `docs/notes/uop-hexagon-measure.md`. Whether it helps needs a device.

## Transfer/compute overlap (`--overlap=dma`)

The second step of the overlap plan in `docs/notes/transfer-compute-overlap.md`. It uses the same analysis as the prefetch: the range
each buffer is read at per outer iteration. A buffer qualifies when that range moves by the same step each iteration, its index
arithmetic is affine (no `/` or `%`), and one iteration's range is at most 64 KB. It gets two static copies of that size,
`nfc_dma<k>`:

    nfc_dma_start(nfc_dma0, &in_0[0], 256);                               /* iteration 0 */
    for (int32_t i0 = 0; i0 < 8; i0++) {
      nfc_dma_wait();                                                      /* iteration i0 has arrived */
      const int32_t* nfc_cur0 = nfc_dma0 + (i0 & 1) * 64;
      if (i0 + 1 <= 7) nfc_dma_start(nfc_dma0 + ((i0 + 1) & 1) * 64, &in_0[0 + (i0 + 1) * 64], 256);
      ... nfc_vsplat(nfc_cur0[((i0) * 64 + r1) - (0 + i0 * 64)]) ...     /* the vector loads read the copy */

The wait comes before the next start, so a single "wait for all" (Hexagon's `dmwait`) is enough. The scalar tail still reads the
original buffer. The kernel name gets `[dma]`.

`nfc_dma_start` copies right away, and `nfc_dma_wait` does nothing (`targets/hvx.rb`, `HVX::DMA`). So the schedule (which copy, into
which half, when) is checked bit for bit on the host and under qemu. The overlap itself needs a device:

- Hexagon's user DMA (`dmstart`, `dmlink`, `dmwait`, v68+) with descriptors built per copy;
- the copies placed in VTCM, which a device allocates through HAP/QuRT, not as static arrays.

The first is written as `--dma=udma` (below); the second is not.

### The user DMA engine (`--dma=udma`)

`--dma=udma` implies `--overlap=dma` and keeps its call sites: only the definitions of `nfc_dma_start` and `nfc_dma_wait` change
(`HVX.udma` in `targets/hvx.rb`; `--dma=shim`, the default, is the copy above). So the schedule is the same, and the copy of
iteration `i + 1` runs on the engine while iteration `i` computes:

- `nfc_dma_start` fills a type-0 (linear) descriptor in a static ring (`NFC_UDMA_RING` = the program's DMA buffers + 2, 32-byte
  aligned slots) and hands it over: `dmstart` for the first descriptor of the program, then `dmlink(tail, desc)` (TVM's
  `HexagonUserDMA::Copy` does the same; llama.cpp only ever uses `dmlink`, which also starts an idle engine). A `release(desc):at`
  fence comes first, as in llama.cpp.
- `nfc_dma_wait` is `dmwait`, which returns when every descriptor handed over is done; it traps if the DM0 status says error.
- The inline asm has a `"memory"` clobber, so clang does not move the loads of a copy above the wait. clang-19 refuses the
  `Y6_dm*` builtins below v68, and the generated C has an `#error` there.

The descriptor (4 words, at least 16-byte aligned):

| Word | Bits | Field |
|---|---|---|
| 0 | 31:4, 3:0 | next descriptor (0 ends the chain); state (0 = ready) |
| 1 | 23:0 | length in bytes (the generator's limit is 64 KB) |
| 1 | 25:24, 26, 27 | type (0 = linear, 1 = 2-D); dst and src compression |
| 1 | 28, 29, 30, 31 | dst and src cache bypass; order; done (set by the engine) |
| 2, 3 | | source address, destination address |

A type-1 (2-D) descriptor adds four words: cache allocation and padding, ROI width and height, source and destination strides, and
width offsets, each 16 bits wide. The generator does not use type 1. Sources: TVM's `src/runtime/hexagon/hexagon_user_dma_descriptors.h`
and `hexagon_user_dma_instructions.h` (v0.18.0), and llama.cpp's `ggml-hexagon/htp/hex-dma.h`. llama.cpp notes that type 1 changed on
v75 (24-bit strides, desc type 9). The Hexagon v68 Programmer's Reference Manual has the format, but it was not consulted here.

What was checked, and how:

- **clang-19** accepts `__builtin_HEXAGON_Y6_dmstart`, `_dmlink`, `_dmpoll`, `_dmwait`, `_dmpause` and `_dmresume` with `-mv68`
  through `-mv73` (it has no `-mv75`), and refuses them with `-mv66`. It also assembles the mnemonics and `release(Rs):at`.
- **qemu-hexagon 8.2.2** cannot decode them. A program with only `dmpoll`, only `dmwait`, or `dmstart` + `dmwait` aborts in
  `decode_packet` (an assertion, not SIGILL), with `-cpu v68` and with `-cpu v73`.
- So the program also has a **model** of the engine. It is used off Hexagon and on Hexagon with `NFC_UDMA_MODEL` defined, and it works
  on the same descriptors. `nfc_dma_start` links the chain the way `dmlink` would. `nfc_dma_wait` walks the chain, checks each
  descriptor's type and flags, copies it, and sets its done bit. A descriptor reused before it is done traps. Because the copy happens
  only at the wait, a read of a copy before its wait sees stale data. (The shim copies at the start, so it cannot catch that.)
- `script_runs` renders every batch with `--dma=udma` and `--dma=udma --tile=2 --prefetch`. It adds `#define NFC_UDMA_MODEL`, and the
  programs then run against the interpreter on the host and under qemu like the rest. Once, with the waits removed, the model's
  results must differ from the interpreter's. `hexagon_runs` also builds each of these programs without the model: compiled,
  assembled and linked with flatlink, with `dmstart`, `dmlink`, `dmwait` and `release` in the assembly. They are not run.
  Linking needed one more instruction form in `tests/hexagon/flatlink.rb` and its oracle. The form is `R_HEX_6_X` on a predicated
  absolute load (`if (!p0) Rd = memw(##addr)`, with `v[0]` in bit 8 and `v[5:1]` in bits 20:16). It was checked against llvm-mc's
  encodings, and by a qemu program that loads from addresses with each of the low 6 bits set.

On a device (a V68 cDSP, `docs/notes/uop-hexagon-measure.md`, "On a device"): every `--dma=udma` program equals the interpreter.
`dmlink` to an idle engine starts it. The coherence risk did not show: copies between cached DDR buffers, with no bypass bits and no
cache maintenance, were right in every run, including runs that alternate two input sets to expose a stale copy. The fence was not
tested without. Two rules from the device:

- **Waiting by done bit needs `dmpoll`.** Spinning on a descriptor's done bit without executing a DMA instruction can stall forever
  when a page the engine needs was not touched by the core; `dmwait`, which these programs use, does not stall.
- **VTCM only for vector reads.** Scalar loads from VTCM cost about 30 ns each; a copy read by `nfc_vsplat(cur[k])` (the `A` row of
  a matmul) made the matmul 5× slower in VTCM. The double-buffered copies stay static arrays in DDR; what goes to VTCM is the
  operand every row reads whole (`--vtcm`, below).

### Operands staged in VTCM (`--vtcm`)

The double-buffered copies are of data whose range moves with the outer loop. The `B` of a matmul does not move: every row of `A`
reads all of it, so with `K` large it comes from DDR again for each row. `--vtcm[=MIN_BYTES]` (implies `--overlap=dma`) copies such
an operand into VTCM once, before the loops, and its vector loads read the copy (`stage_plan` in `render.rb`):

- **Which buffers.** The footprint of the kernel's loads (`footprint`) is the same at the first and the last outer iteration; every
  load of the buffer is a vector load (a splat would be a scalar load from VTCM); the indexes are affine; the buffer is not a
  double-buffered copy already; and the range is at least `MIN_BYTES` (default 256 KB) and under 16 MB (one descriptor). The scalar
  tail loops keep reading the buffer itself.
- **Where.** The caller's VTCM: `nfcuop_set_vtcm(base, bytes)` before `nfcuop_run`, 128-byte aligned (a device gets it from
  `HAP_compute_res`). Each kernel's copies start at offset 0, since one kernel's copies are done before the next starts. A kernel whose
  copies do not fit reads its operands where they are, so a program run without VTCM computes the same values.
- **When.** The copy is `nfc_dma_start` (the user DMA engine with `--dma=udma`, the shim otherwise) before the loops. The loop's
  first `nfc_dma_wait` waits for it, or a wait right after it when the kernel has no double-buffered copy.
- **Alignment.** The copy starts at the range's first element rounded down to 32, so a load aligned in the buffer stays aligned.
- **In chunks** (`chunk_plan`). In a reduction whose staged operands' rows move by a fixed step along a reduced axis (`B[k, :]`
  along `k`), the operands are staged in chunks of `kc` rows, about `--vtcm-chunk=BYTES` (default 256 KB) of them, `kc * d` a
  multiple of 32 elements so each chunk's copy starts aligned. A chunk loop around the kernel's loops waits for chunk `c`, starts
  the copy of `c + 1` into the other half, and runs the loops over `k` in `[nfc_k0, nfc_k1)`; each accumulator starts from the
  sums of the chunks before it, read back from the output (`nfc_k0 ? nfc_vld(out) : 0`). The scalar tail computes its whole sum in
  the first chunk. Such a kernel has no double-buffered row copies: their wait at every row would wait for the next chunk too (a
  wait is for every copy started), and with `B` in VTCM they gained nothing. Two chunks have to fit in the VTCM given; else the
  kernel runs as one chunk on the buffers where they are. An operand larger than the VTCM is staged so; one that is one chunk
  anyway is staged whole as above. The kernel name says `[vtcm chunks kc]`.

Tests: `script_runs` renders every batch with `--overlap=dma --vtcm=0` and `--dma=udma --vtcm=0 --tile=2` (any size, so the small
batches stage too), and in chunks with `--overlap=dma --vtcm=0 --vtcm-chunk=0` (as few rows as stay aligned, so a last chunk is
short), `--dma=udma --vtcm=0 --vtcm-chunk=4096 --tile=2` and `--auto --vtcm=0 --vtcm-chunk=0 --tile=3` (at least 6 chunked kernels; linking them needed one more `flatlink.rb` form, a
predicated store to an absolute address, `if (p0.new) memw(##sym) = Rt`: `v[3:0]` in bits 6:3, `v[5:4]` in bits 17:16), with `NFC_VTCM_TEST`, which binds a static array as the VTCM on the host and under qemu. Once, with the copies
removed, the results must differ. Binding it needed one more form in `tests/hexagon/flatlink.rb` and its oracle: `R_HEX_6_X` on a
predicated store of an extended immediate (`if (p0) memw(Rs+#u6) = ##sym`, `v[4:0]` in bits 4:0 and `v[5]` in bit 13, checked
against llvm-mc encodings of all 12 forms).

On a V68 cDSP the `[16,1024] @ [1024,256]` int32 matmul runs in 628 µs with `--dma=udma --vtcm` and `B` whole, 612 µs in chunks,
against about 1,950 µs plain and 1,440 µs with `--dma=udma`; a `[16,4096] @ [4096,256]` one, whose 4 MB `B` does not fit the
2 MB of VTCM given, in 2,290 µs in chunks against 25,800 to 30,200 µs plain (`docs/notes/uop-hexagon-measure.md`, "On a device").

### Per kernel (`--auto`)

On the device no one option wins every case: the copies (`--dma=udma`, with `B` staged by `--vtcm`) win the matmuls, `--prefetch`
wins the streaming elementwise kernels, and each costs the other's kernels time (the user DMA takes the large elementwise case from
about 430 µs to 770 µs; `--prefetch` makes the K×8 matmul slower than plain HVX). A program has kernels of both kinds, so `--auto`
chooses per kernel:

- a **reduction** (a sum over `k`: its operands are read by more than one output row, and what pays is copying the rows of `A`
  beside the compute) gets the double-buffered copies, as `--overlap=dma`;
- **any other kernel** (each element read once: what pays is fetching the next row into L2 early) gets `l2fetch`, as `--prefetch`;
- **both** stage an operand that every outer iteration reads whole, as `--vtcm` (its `MIN_BYTES` if given, else 256 KB).

`--dma` still picks the engine (the shim by default, so `--auto` alone runs anywhere; `--auto --dma=udma` is the device's form).
A prefetch skips a buffer that is copied or staged. Tests: `script_runs` renders every batch with `--auto` and
`--auto --vtcm=0 --dma=udma --tile=2`, and at least two programs must get both copies and `l2fetch`. On the V68 cDSP
`--auto --dma=udma` was within the run-to-run noise of the fastest single option in each of the six cases
(`docs/notes/uop-hexagon-measure.md`, "On a device").

### Alignment

With `--overlap=dma` the vector loads and stores that the renderer can prove 128-byte aligned are written `nfc_vlda` / `nfc_vsta`
(`targets/hvx.rb`, `HVX::ALIGNED`: a `memcpy` through `__builtin_assume_aligned(p, 128)` on Hexagon, plain `nfc_vld` / `nfc_vst` on
the host, whose buffers are not 128-byte aligned). clang then emits one `vmem` instead of two and a `valign`, or `vmem` instead of
`vmemu`. The proof (`render.rb`, `residue` and `aligned_loads`):

- **The buffer starts 128-byte aligned.** The inputs and outputs (a Hexagon caller passes them so, as `HexagonModule`'s harness
  does), the intermediates (the arena is placed at 128 bytes in this mode instead of 16), and the copies (`nfc_dma<k>`, whose halves
  are a multiple of 32 elements).
- **The index is a multiple of 32 elements for every value of the loop variables.** Index arithmetic without `/` or `%` is affine, so
  its value with every variable at 0 and its step for each variable (`j` steps by 32) decide it. A copy's index is relative to the
  copy's start, `lo0 + outer * d`.
- **A copy starts where its loads align.** It starts `s < 32` elements before the iteration's range, `s` chosen so that the most
  vector loads of the buffer land on a multiple of 32 in the copy: 0 when they are aligned relative to the range (the rows of `p` and
  `q`), the range's start mod 32 when they are aligned in the buffer itself (the copy then starts at an aligned source address). It
  is 0 when the copy would start before the buffer or exceed 64 KB.

This was the whole slowdown of the int32 matmul with copies (50,971 packets, +43%): `B` is not copied, but without the proof its rows
were unaligned loads, because `nfcuop_run`, larger with the copies, was no longer inlined into the harness where clang saw that
`in_1` is aligned. Now 36,003 against 35,550 without copies (`docs/notes/uop-hexagon-measure.md`). The default output does not use
the proof: it stays the library's `render_hexagon` source, which `test_hexagon` compares.

## int8 matmuls in `vrmpy`

HVX's `vrmpy` multiplies 4 byte pairs per 32-bit lane and adds them into the lane: 128 multiply-adds per instruction. `render.rb` uses
it for a reduction `sum_k int32(A[.., k]) * int32(B[k, n])` over int8 `A` and `B`. The casts may come before or after the movements,
and movements or casts stored as buffers are read through. The conditions:

- the lanes run along `n`;
- `B`'s rows are contiguous along `n` and do not depend on the outer loops;
- `A` is the same for every lane and contiguous along `k`;
- `K` is a multiple of 4.

A weight stored `[N, K]` (`B = w^T`) does not qualify. Neither does `K = 30`. Both keep the existing code.

- **The form.** `Vx.w += vrmpy(Vu.ub, Rt.b)`: the vector's bytes unsigned, the 4 bytes of a scalar register signed and the same for
  every lane. So the `A` word is the scalar operand as it is loaded, with no `vsplat`. The operand semantics (which side is signed,
  byte `q` of `Rt` pairing with byte `q` of each lane, the accumulation wrapping) were checked under qemu against a C reference.
- **Packing.** A lane needs `B[k..k+3, n]` as 4 consecutive bytes, so before the loops `B` is packed 4 rows at a time into
  `pk[k / 4][n][k % 4]` (a static array). With HVX this is two rounds of `vshuff`, for 128 columns at a time. The operand order of
  `vshuff` was checked under qemu. `B` is signed and `Vu` unsigned, so each byte is packed as `B + 128` (`xor 0x80`, one `vxor` per
  row of 128 bytes).
- **The offset.** `sum_k A[k] * (B[k] + 128) = C + 128 * sum_k A[k]`, so each row's accumulators start at `-128 * sum_k A[i, k]`
  instead of 0. The row sum is taken once per row, before the loop over the lanes, by `nfc_asum`: on Hexagon one scalar `vrmpybsu`
  (signed bytes times ones) with accumulation per 8 bytes of `A`.
- **The `A` word.** `A[.., k..k+3]` is already 4 consecutive bytes, loaded as one word. The word is loaded with an alignment hint
  (`nfc_ld4a`) when its offset is a multiple of 4 for every loop index. Buffers start 128-byte aligned (the arena, the harness's
  inputs). Without the hint, clang assembles the word from 4 byte loads (with `vrmpybv`, 16.2k packets instead of 9.0k).
- **Exactness.** A sum of 4 products of an int8 and a byte in 0..255 fits an int32, the accumulator and the correction are int32 sums
  that wrap, and the offset cancels exactly modulo 2^32. So this is the interpreter's value bit for bit.
- **Off Hexagon** `nfc_vrmpybus_acc` and `nfc_asum` are plain C (`HVX::VRMPY`), so the host runs the same program.

The reduction loop is now 8 `vrmpy` in 9 packets (with a splat per `vrmpy`, as `vrmpybv` needed, it was 8 in 14): one vector load
of packed `B` and one word load of `A` per `vrmpy`, which the core issues in the same packet.

## Checks

`target_forms` (above) checks the HVX table. `int8_graphs` adds int8 matmuls (three in `vrmpy`, one of them with an `A` whose
words are not aligned; a transposed weight and `K = 30` not), hir's quantization operators lowered (MatMulInteger and QLinearMatMul in
`vrmpy`; a MatMulInteger of a QuantizeLinear's output not, as the quantization is fused into its loop) and int8 arithmetic (wrapping, division, shifts, saturating conversions). Each is rendered by `render_hexagon` and by the script,
and run against the interpreter. `script_runs` in `tests/uop/test_hexagon.cpp`, when `ruby` is there: for every batch, the script's Hexagon source equals
`render_hexagon`'s and its host source equals `render_c`'s (when `render_c` places every intermediate in the arena), with the same kernel
names, counts and arena size. Each batch is also rendered with `--tile=2`, `3` and `4`. The 9 programs that tile something (the random
graphs, the matmuls and the numpy layer's `relu(x @ w + bias)`) join the batches: run on the host against the interpreter bit for bit, and
built for Hexagon with the HVX checks on their assembly, then run under qemu-hexagon in CI. Each batch is also rendered with
`--prefetch`, `--prefetch --tile=2`, `--overlap=dma` and `--overlap=dma --tile=2 --prefetch`; those that prefetch or copy something
join the batches too (an `l2fetch` in their assembly where they prefetch). So do `--dma=udma` and `--dma=udma --tile=2 --prefetch`,
with the engine's model, and each is also built without it ("The user DMA engine", above), and the `--vtcm` and `--auto` renderings. An
unknown option is an `Error`. Also run by
hand with `NFCUOP_KERNEL_SCRIPT` set: `test_nn` (157 checks) and `np_compat` (its results byte-identical to `render_c`'s).

## What tiling does (static counts; executed packets in `docs/notes/uop-hexagon-measure.md`)

An `[8,64] @ [64,128]` int32 matmul, compiled by clang-18 (`-mv68 -mhvx -O2`): in the innermost hardware loop, `--tile=1` has 2 HVX loads per
vector multiply (an unaligned load is two `vmem` and a `valign`) and 2.75 to 3.0 packets per vector multiply. `--tile=4` has 0.5 loads per
vector multiply and 2.4 packets per vector multiply. Nothing has been timed on a device.

Executed under qemu-hexagon, the picture is different (`docs/notes/uop-hexagon-measure.md`): for the plain matmul, `--tile` saves
nothing (`--tile=4` costs 11% more packets), because the loop is bound by HVX's two-instruction 32-bit multiply, not by loads. For the
numpy layer's matmul, `--tile=2` cuts packets by 28%.

Next experiments: aligned vector loads where the offsets are multiples of 32 elements (the loads are `memcpy`s, so clang cannot assume
alignment and emits the `valign` pairs) outside `--overlap=dma` too, where it has them ("Alignment" above), and qf32 float vectors
(`docs/notes/uop-hexagon.md`), both for the script first.
