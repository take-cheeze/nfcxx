- `tools/axera/plamo3/run_bulk.py`: the tokens every prompt starts with (the chat template's first 8) are computed once
  and shared by all texts (`common.bulk_decode(shared=)`): 85 -> 105 tokens/s on short sentences, same outputs.
