# Axelera Metis AIPU (Voyager SDK) estimator in Ruby (`scripts/uopgen/targets/metis.rb`)

`scripts/uopgen/targets/metis.rb` ports the docs-derived Metis AIPU op-support table and graph partition/constraint estimator from `onnx-simplifier/scripts/axelera/` (`voyager_op_support_data.py`, `voyager_ops.py`, `voyager_simulator.py`) to Ruby (CRuby 3.x stdlib only), consuming `UopGen::Graph` (`nfcuop::graph_json`):

- `OP_SUPPORT`: 31 opset-17 Metis AIPU operators (`:supported` vs `:constrained`, with prose-only constraints marked).
- `UopGen::Metis.evaluate_constraints(op_name, node)`: evaluates documented static constraints (`Add`/`Sub`/`Mul` `[N,C,H,W]`/`[1,C,1,1]`/scalar & non-constant same-shape rule, `Transpose`/`Pad`/`Slice`/`Reshape` rank <= 4), returning `:satisfied`, `:violated`, or `:unknown`.
- `UopGen::Metis.partition(graph)`: partitions a `UopGen::Graph` into AIPU-supported, constrained, and CPU-fallback nodes (`:full` / `:partial` / `:none` coverage, `npu_node_fraction`, `cpu_fallback_op_types`, `violations`).

## Running it

```bash
tests/uop/metis/run.sh   # runs ruby tests/uop/metis/test_metis.rb
```

## Not covered

- `axelera.compiler.quantize()` / `compile()` (`voyager_backend.py`) and ONNX graph legalization (`legalize.py`) remain in `onnx-simplifier` (they require `axelera-devkit` / `onnx`).
