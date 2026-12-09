# Hexagon graph program emitter (`scripts/uopgen/targets/dsp_graph.rb`)

`UopGen::DSPGraph` turns a captured list of kernel calls into one standalone cDSP program. This is how `tools/hexagon-llm`'s
PLaMo 3 and Qwen3 programs are built. It is ported from the tinygrad fork (`onnxsim/tinygrad`, branch `q8b-qwen3-hmx-q4-threads`,
be988c8ef), which still generates the kernels themselves:

| Ruby | fork source |
|---|---|
| `emit`, `hmx_overlap_pairs`, `vgather_kernel`, `vtcm_access_ok?`, `core_param` | `tinygrad/runtime/support/dsp_graph_v65.py` |
| `pack`, `pack_container`, `input_blob`, `compile_kernels`, `build`, `qemu_main_c`, `kernel_flags` | the same file |
| `schedule`: `sink_calls`, `hoist_out_of_hmx_chains`, `pull_raw_tile_readers`, `keep_attention_vtcm` | `examples/dsp_graph_onnx.py` |
| `emit_skel_c`, `emit_client_c`, `emit_tg_graph_idl`, `emit_hmx_runtime_h` (verbatim) | `tinygrad/runtime/support/dsp_graph_files` |
| `MOCKDSP_BOILERPLATE` | `tinygrad/runtime/ops_dsp.py` |

## A capture

A capture is plain data: regions (one per base buffer: its size, and its bytes when it is a weight) and calls. Each call has a
kernel name, its C source, its arguments as (region, byte offset, byte size) views, which of them it writes, and a thread count:
non-zero means a `DSP_THREADS` kernel with a trailing core id, run as slices on the skel's qurt pool. The capture also lists the
graph's inputs, its output view and its recurrent state (`G_ST_*`: input index, offset and length of the output slice that feeds
it, and whether the program writes it in place).

`tools/hexagon-llm/common/dump_dsp_capture.py` records one from the fork as `capture.json` and `regions.bin`. It runs the fork's
`examples/dsp_graph_onnx.py` unchanged and records what `dsp_graph.capture` returned and what `emit` and `pack` were given;
`load_capture` reads that back.

## What emit plans

`emit(outdir, capture, env)` writes:
- `k<n>.c`: one per distinct kernel (source, and which of its arguments sit in VTCM).
- `graph.h`: the call table, region sizes and offsets, and pool and HMX-lock calls.
- `blob.bin`: the weights, each region padded to 128 bytes.

`env` holds the settings the fork reads from its environment, with the fork's defaults:

- **`DSP_GRAPH_REUSE`** (on in `dsp_graph_onnx.py`): scratch regions share one arena, placed by liveness, first fit.
- **`DSP_GRAPH_VTCM_KB`** (HMX programs): intermediates move into VTCM past the HMX tile pool. Placement has three passes:
  - first fit, ordered by uses per byte-call held;
  - then eviction by traffic;
  - then a refill (`DSP_GRAPH_VTCM_REFILL`).

  `/* vtcm-params */`, `/* vtcm-gathered */`, `/* vtcm-resident */` and `/* hmx-tile */` comments in kernel sources steer it.
  Only regions some call writes whole and every kernel accesses as whole HVX vectors are eligible. Their software prefetches
  become no-ops (`DSP_GRAPH_VTCM_NOFETCH`).
- **`DSP_GRAPH_HMX_OVERLAP`**: an HMX call and a nearby independent threaded call run together. The pool takes the threaded
  call's slices while the graph thread holds the HMX lock (`G_PARALLEL_HMX`). `DSP_GRAPH_HMX_OVERLAP_BUDGET` caps the live
  range the move costs.
- **`DSP_V65_VGATHER`** (v65): a u16 table lookup over a constant 65536-entry table becomes HVX `vgather` from VTCM.
- **`HMX_VTCM_KB`**, **`DSP_V65_PERF_VOTE`**: passed into `graph.h`.

`schedule` reorders calls before `emit`, as `dsp_graph_onnx.py` does:
- **Sink:** each call moves to just before its first dependent call.
- **Hoist:** independent calls move out of HMX producer/consumer chains.
- **Pull:** raw-tile readers move up next to their producers.
- **Attention:** the hand-written attention's S, softmax and P @ V calls stay together.

`emit_capture` runs both. Python's `sorted` is stable and Ruby's `sort_by` is not, so every sort carries its input position as
a tiebreak.

`build` makes the FastRPC skel (`tg_graph.so`) and the Android client with the Hexagon SDK (`HEXAGON_SDK_ROOT`,
`HEXAGON_TOOLCHAIN`, `NDK_CLANG`). `pack` writes the runner artifact (`tghx`) that `onnx-remote-hexagon-worker` loads. Its layout:
- the magic `TGHXV65\0` / `TGHXV68\0`, and a u32 file count;
- for each file: a u32 name length, the name, a u64 size and the bytes;
- the files `tg_graph.so`, `blob.bin` and `program.txt`.

## Checks (`tests/uop/hexagon_graph/run.sh`)

`fixtures/` holds three captures of the fork, made by `mk_fixture.py`:
- **`default`:** a tiny PLaMo 3 (hidden 128, 2 layers, random weights) exported as the Q8B program (`export_q8b.py`: 8 rows,
  int4 HMX GEMMs, the LM head on the DSP, in-place state).
- **`overlap_vtcm64`:** the same with a 64 KB VTCM arena (the eviction pass) and HMX overlap on.
- **`threads`:** an attention graph whose kernels are threaded, one of them paired with an HMX call.

Replaying each must give the fork's call order and, byte for byte, its `graph.h`, every `k<n>.c` and `blob.bin` (141 checks).
The test also checks the artifact container, the input blob, the source scans, and the `vgather` rewrite of a synthetic kernel
against the fork's output.

Checked by hand when ported:
- **The build:** `build` and `pack` on the `threads` capture give the fork's `tg_graph.so` byte for byte, linked from the same
  kernel objects. One kernel compiled from a different directory gets different register allocation: the SDK's `hexagon-clang`
  output depends on the source path.
- **On the board:** both artifacts run on the Radxa Dragon Q8B with the same result against onnxruntime (relative error 8.2e-7)
  and the same time (2.84 ms).
