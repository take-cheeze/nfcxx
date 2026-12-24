- `tools/axera/plamo3`: PLaMo 3 on the AX8850 with 32-row three-core layers, Medusa draft trees and token choice on the card
  (`run_tree.py`): prefill of a 33-token prompt 5.4 s -> 0.30 s, decode 176 -> 104 ms/token over four prompts. Logits, K/V and
  attention inputs are 16-bit (some were silently 8-bit). `axcl_session` plans can queue models back to back (`Plan.queue`).
  Pulsar2 builds run without transparent huge pages (a layer 9-10 min -> about 3 min).
