- `scripts/uopgen/metis_gen.rb MODEL.onnx OUT`: Metis programs from quantized ONNX CNNs, without Python. ResNet-18/50, MobileNetV2/V3 and
  ShuffleNetV2 run on the card bit-exact with the lowered graph. Sums whose operands have scales of their own are a new op, `qadd`; values with a lopsided
  range (hard swish) have a zero point, and products of them are `qmul`.
- `scripts/uopgen/expr.rb`: element-wise functions as trees, shared by the Hexagon, Metis and XDNA generators. XDNA's decoder import takes
  HardSwish, HardSigmoid, LeakyRelu, Clip, Neg and Exp with it.
