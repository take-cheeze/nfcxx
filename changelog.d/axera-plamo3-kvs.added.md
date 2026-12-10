- `tools/axera/plamo3`: PLaMo 3 greedy decode on the AX8850 with the K/V caches resident on the card. `build_layer_split(kv_split=True)` gives one
  cache input and one new-slot output per KV head, so the new K/V are bound straight into the cache instead of copied:
  176 ms/token (5.7 tok/s) end to end.
