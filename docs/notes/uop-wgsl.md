# WGSL rendering (WebGPU)

`lib/uop/nfcuop_wgsl.hpp` renders a UOp graph as a WebGPU compute shader (WGSL). It is the WebGPU counterpart of the C
renderer (`nfcuop_cgen.hpp`, docs/notes/uop.md, "C rendering"); the C backend is unchanged.

```cpp
nfcuop::WgslProgram p = nfcuop::render_wgsl(root);  // p.source: the WGSL module; p.kernels: in order; p.buffers
```

## What is rendered

| | rendered | refused with `Error` |
| --- | --- | --- |
| dtypes | Float32 (`f32`), Int32 (`i32`), Bool (`u32` storage, 0 or 1; `bool` in expressions) | Int8, Int64, Float64: no WGSL type here |
| ALU | every op of `Op`, on the dtypes the interpreter defines it for, and `Cast` among the three dtypes | a constant zero divisor of `IDiv` or `Mod`; a non-finite Float32 constant |
| reductions | `ReduceSum`, `ReduceMax` over any axes, Float32 and Int32 | a Bool reduction |
| movement | `Reshape`, `Permute`, `Expand`, `Shrink`, `Pad` (zero), `Flip` | |
| roots | an operation, a `Const` (a fill kernel), a `Var` (its own input buffer, no kernel) | an empty tensor |
| size | up to 65535 * 64 elements per node (one dispatch dimension) | a larger node, such as the expanded product of a 256 x 256 matmul |

- Each operation node is one kernel (one `@compute` entry `k<id>`) with its own storage buffer `b<id>`. There is no fusion,
  so a node is computed once and every user reads its buffer. A `Var` is an input buffer named after the variable. A `Const`
  is a literal in the kernels that read it.
- A movement node gathers one source element per output element; the source index is written out from the output
  coordinates with the strides as constants. `Pad` writes zero outside the source (one unsigned compare per padded axis).
- A reduce kernel has one invocation per output element. It starts from the first element of the reduced axes and goes on
  with nested loops over the reduced axes, outermost first, so the order is row-major as in `evaluate_array`.
- Each kernel binds only the buffers its code reads, and its output (`WgslKernel::bindings`): a WebGPU stage allows 8
  storage buffers by default, a graph can have more, and a pipeline's automatic layout has only the buffers the code uses.
- Helper functions (`nfc_isnan`, `nfc_fmax`, `nfc_expm1`, `nfc_log1p`, `nfc_f32_to_i32`) are emitted only when a kernel
  uses one, so a Float32 add/mul/sum module has none.

### Semantics, against the interpreter

- Int32: `+`, `-`, `*` and `Neg` wrap. `IDiv` truncates; `Mod` is `a - (a / b) * b`, the truncated remainder (see below).
  `INT_MIN / -1` wraps and `INT_MIN % -1` is 0, as in the interpreter. `Shl` and `Shr` follow numpy's rule for a count
  below 0 or at least 32 (0, or the sign fill); a constant count is decided when rendering, because WGSL rejects a
  constant count of 32 or more even in an untaken `select` branch.
- Float32 `Max` and `ReduceMax` ignore a NaN operand (C's `fmax`, the interpreter's rule), and float compares and the
  Float32 to Bool cast test NaN by its bits. WGSL lets an implementation assume there is no NaN, and one did (below).
- Float32 to Int32 truncates toward zero and saturates, NaN to 0 (`Scalar::from_double`).
- `Round` is WGSL's `round`, ties to even, as `nearbyint` in the default mode.
- `Expm1` and `Log1p` use Kahan's and Goldberg's forms (no cancellation near 0); `Log10` is `log2(x) * log10(2)`.
- WGSL does not require correctly rounded division, `sqrt` or transcendental functions. The cases allow 1e-6 relative
  error for arithmetic and 2e-4 relative plus 1e-5 absolute for transcendental functions. The largest absolute errors
  seen on the four devices below: NVIDIA 7.6e-6 (`cosh`, values up to 74), Radeon and lavapipe 5.9e-5 (`acos`, values
  up to 3), SwiftShader 4.2e-4 (`tan` at 1.4, where tan is 5.8). Arithmetic was exact or one ulp.

## Running it

`tests/uop/wgsl/run.sh` builds `tests/uop/test_wgsl.cpp`. That program checks the golden text and the refusals, and writes
one case file per coverage case (67 cases: every rendered op, with edge values such as wrapping, out-of-range shifts, NaN
and infinite inputs, rounding ties and saturation). The script then runs every case module on WebGPU and compares it with
the interpreter's values (`tests/uop/wgsl/runner.js`, shared by all runners). Integer and Bool results must match
exactly; floats within the case's tolerance, NaN and infinities exactly.

The first runner found is used (`UOP_WGSL_RUNNER=deno|playwright|chrome` forces one):

- **deno** (`run_deno.js`): Deno's WebGPU, wgpu over Vulkan, GL or Metal. On Linux, `run.sh` puts the system Vulkan
  loader on `LD_LIBRARY_PATH` (a Nix-built deno does not find it), and `VK_ICD_FILENAMES` picks the driver.
- **playwright** (`run_playwright.cjs`): Playwright's Chromium, SwiftShader when there is no GPU. CI runs this one, in the
  SYCL step of `pathb-test`, with `UOP_WGSL_REQUIRE=1`.
- **chrome**: `run.html` in headless Chrome (macOS, over Metal).

Without any, the WebGPU run is skipped and only the C++ checks run. `tests/uop/wgsl/dawn/run.sh` (Dawn, native) still runs
only the two original Float32 cases.

All 67 cases pass on each of these, run 2026-12-08 on one Linux machine:

| runner | device |
| --- | --- |
| deno 2.8.3, Vulkan | NVIDIA GeForce RTX 5050 (vendor 0x10de) |
| deno 2.8.3, Vulkan | AMD Radeon, Mesa RADV (vendor 0x1002) |
| deno 2.8.3, Vulkan | lavapipe, Mesa's CPU Vulkan (1.6 s for all cases) |
| Chromium build 1243 (Playwright) | SwiftShader (google/swiftshader) |

## What the GPUs did that WGSL does not promise

Found while adding the cases, with direct probes on the NVIDIA RTX 5050 through deno's Vulkan backend. The Radeon gave the
defined results for both probes.

- **i32 `%` gave wrong results**: `-7 % 2` was 1 and `7 % -2` was 7 (WGSL defines -1 and 1, the truncated remainder).
  `a / b` was right, and `a - (a / b) * b` gives the defined remainder, so the renderer emits that.
- **Arithmetic on a non-finite constant was folded wrongly**: storing `bitcast<f32>(v)` with `v = 0x7f800000u` in a `var`
  gave infinity, but `x * bitcast<f32>(v)` gave 0 for every x. Infinity read from a buffer multiplied correctly. WGSL
  constant expressions may not be infinite or NaN at all, so non-finite constants stay refused; infinite and NaN inputs
  are covered.
- **`NaN != 0.0` was false** (before the bit test), as WGSL allows when an implementation assumes no NaN.

## Not covered

- Int8, Int64, Float64, Bool reductions, and symbolic (dynamic) shapes.
- Fusion: one kernel per node, as before. tinygrad fuses (see `docs/notes/uop-tinygrad-compare.md`).
- A dispatch is one dimension of 64-wide workgroups, so a node has at most 65535 * 64 elements, and larger nodes are
  refused. Without fusion, a matmul materializes its expanded n^3 product, so `bench_np`'s matmul (n = 256 and up) is
  refused: it renders since the movement ops came in, but its program would not pass WebGPU validation (262144
  workgroups at n = 256; at n = 1024 the buffer alone is 4 GiB). A 2D dispatch, or fusion, would lift this.
- Division by zero: the interpreter throws, WGSL gives the dividend. Only a constant zero divisor is refused.
