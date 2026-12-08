# XDNA2 Layer-Sequential Engine (`UopGen::XdnaLayerEngine`)

Pure-Ruby port of the AMD XDNA2 (AIE2P / Strix Halo) host-side layer engine from `onnx-simplifier` (`scripts/xdna/layer_engine.py`).

## Scope

- **Arena layout (`Layout`, `layout_for`, `to_arena`, `from_arena`)**:
  - 32 AIE2P cores (`8 columns x 4 rows`), `512 B` per core region, `16 KB` (`SLOT_BYTES`) per activation arena slot, `8`-channel blocks (`TILE = 8`).
  - Dense `[pixel][channel]` ↔ core-region arena conversion.
- **Job model & chunk planner (`Job`, `valid_taps`, `plan_chunks`, `n_chunks`)**:
  - Supports `conv`, `dw`, `lut`, `copy`, `up`, `maxpool`, `pool`, `add`, `gap`, `bmul`, `avgpool`, `d2s`, `amm`, and `cgather` modes matching `kernels/layer_engine.cc`.
  - Automatically prunes out-of-bounds 3×3 taps (`valid_taps`), pads non-multiple-of-8 output channels, and splits reduction steps across weight slots (`ENGINE_SLOT_BYTES = 4096`, `DESC_BYTES = 192`).
- **Descriptor & weight stream packer (`pack_job`, `pack_desc`, `unpack_desc`)**:
  - Emits `[COLS][n_chunks][ROWS]` binary weight objects containing the 48-word (`192 B`) `int32` descriptor, transposed `[k][n]` int8 tiles (or LUT / copy / d2s / cgather tables), and aligned `int32` bias vectors.
- **Arena slot allocator (`assign_slots`, `arena_slots`)**:
  - Liveness-based physical arena slot reuse with `pinned` input slots and `keep` output slots.
- **Reference evaluator (`reference`, `rse`)**:
  - Bit-exact pure-Ruby integer reference with symmetric round-half-to-even shift (`rse`) matching AIE2P `srs`.

## Running Tests

```bash
tests/uop/xdna/run_layer_engine.sh
```
