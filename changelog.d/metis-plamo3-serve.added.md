- `tools/metis-llm/plamo3/plamo3_serve.cpp`: PLaMo 3 serving on the Metis without Python, a C++ program over the SDK's C runtime
  that also is an onnx-remote worker (`generate`: whole requests). Same tokens as `plamo3_hybrid.py run`, 507 against 488 tok/s
  over 1024 requests. CI runs its scheduler and protocol on a fake card.
