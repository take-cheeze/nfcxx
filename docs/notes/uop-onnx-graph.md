# What the ONNX front ends share

`lib/uop` reads any ONNX model into UOps (`Graph::from_onnx`), and all its back ends start from those. The Ruby generators for accelerators
start from the ONNX operators, because they map whole ones: a convolution with its requantization, an attention. Each has a walk of its
own over the graph. What does not depend on the target is in `scripts/uopgen/targets`:

- `onnx_model.rb`: the file. Nodes, attributes, tensors (external ones too), without the protobuf gem.
- `onnx_graph.rb`, `UopGen::OnnxGraph`: what every walk asks.
  - `Constants.new(graph)[name]`: a constant's numbers (`Const`), from an initializer or a `Constant` node, of any type that has numbers here
    (Float16 too); nil if the value is computed. It is read once, and its data is frozen.
  - `Constants#tensor(name)`: the same with its bytes not unpacked, for weights that are large or only copied; `#scalar(name, types)`,
    `#ints(name, types)`: a constant as one number, or as integers; `#later(name) { tensor }`: one that a generator works out if it is asked for.
  - `Constants#quant(scale, zero)`: a node's scale and zero point; `#dequantized(node)`: a constant behind a `DequantizeLinear`, per tensor or
    along an axis; `#quantized(node)`: one behind a `QuantizeLinear`.
  - `window(node, spatial, kernel)`: strides, dilations and padding of a convolution or pooling, with defaults and `auto_pad` resolved.
  - `same_pads`: that alone. `scripts/onnx_legalize.py` has it in Python; both are tested on `tests/uop/onnx_graph/same_pads.json`.
  - `uses(graph)`: how often a value is read or returned; `makers(graph)`: the node that makes a value; `readers(graph)`: the positions of the
    nodes that read it, twice if a node reads it twice.

It raises `OnnxGraph::Error` for what it does not know; a generator refuses the model with the node's name.

| Uses it | For |
| --- | --- |
| `scripts/onnx-nvdla.rb` | constants, quantization, windows, uses |
| `scripts/onnx-veryl.rb` | constants |
| `targets/metis_onnx.rb` | constants, quantization, windows |
| `targets/onnx_dsp.rb` (Hexagon) | constants, quantization, windows, readers |
| `targets/xdna_chain_onnx.rb` | constants, makers, readers |
| `targets/metis.rb`, `targets/voyager.rb` | `same_pads` |

Hexagon takes a Float16 number as an operand in memory, not as part of an expression: it asks `scalar` for the other types only.

What is not to be shared: the fusion, the memory layout and the checks of a target, and a target's own limits (the Metis takes padding only if
it is the same on all sides).

Tests: `tests/uop/onnx_graph/test_onnx_graph.rb`, run by `tests/uop/metis/run.sh`; `tests/uop/hexagon_graph/test_onnx_dsp_consts.rb`.
