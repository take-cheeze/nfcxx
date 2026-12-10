- `tools/axera`: the rest of onnx-simplifier's `scripts/axera`, moved here (the codegen pieces were already Ruby under
  `scripts/uopgen/targets/axera*`): Pulsar2 compatibility checks, the fixture-reading `.axmodel` / MCode emitters,
  decoders and patchers, the AXCL session and step runners, the pulsar-free LLM decode (`llm_pulsar_free/`, Qwen3 on the
  AX8850; the PLaMo 3 decomposition), device runners, host driver patches, their tests and write-ups. The 85 MB of Pulsar2 fixtures
  stay out of git (`fetch_fixtures.sh` takes them from onnx-simplifier's history).
