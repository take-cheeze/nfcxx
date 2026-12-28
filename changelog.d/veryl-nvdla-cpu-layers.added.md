`scripts/onnx-nvdla.rb` no longer refuses a network for `Sigmoid`, `Tanh`, a dilated or grouped convolution, `Add` with broadcasting or an average that
leaves the padding out: those layers run on the CPU, between the module's.
