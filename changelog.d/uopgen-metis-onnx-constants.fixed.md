- `metis_onnx.rb`: float weights behind a QuantizeLinear / DequantizeLinear pair were multiplied by their scale once too often, and an int8 zero
  point in a `Constant` node was taken for uint8, which gave a wrong range. Both were silent.
