- `tools/axera/plamo3`: PLaMo 3 on the AX8850 with 32-row three-core layers and Medusa draft trees (`run_tree.py`): prefill of a
  33-token prompt 5.4 s -> 0.32 s, decode 176 -> 114 ms/token over four prompts, same tokens as plain decoding on the card.
  Pulsar2 builds run without transparent huge pages (a layer 9-10 min -> about 3 min).
