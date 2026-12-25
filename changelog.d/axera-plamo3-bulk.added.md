- `tools/axera/plamo3/run_bulk.py`: PLaMo 3 translates many texts at once on the AX8850, 32 decoding together over one
  shared cache (`common.bulk_decode`; a pass may cover slots in use, whose rows compute them again). 64-row layers with a
  2048-slot cache: 78.8 tokens/s over 128 short sentences, against 4.7 one at a time. `build_layer_split(pv_chunk=)` and
  scattered calibration (`CALIB_SLOTS`) for the larger layers; `slot_check.py` checks a layer with its cache spread out.
