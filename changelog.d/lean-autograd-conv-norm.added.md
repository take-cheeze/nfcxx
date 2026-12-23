- The proved autograd (`lean/Autograd`) covers `Softmax`, `LogSoftmax`, `ReduceSum`/`ReduceMean` over any axes,
  `Squeeze`, `Unsqueeze`, `Reshape`, `MatMul` with batch axes, `LayerNormalization`, `InstanceNormalization`,
  inference `BatchNormalization`, `Conv` over two spatial axes (stride, dilation, padding; no groups),
  `AveragePool` and `MaxPool`. New proved instructions: constants, squeeze/unsqueeze, reshape, an index table read
  (`take`) with its adjoint (`put`), a maximum, softmax and log-softmax, and the batched matrix product. Tanh and
  sigmoid no longer emit a tensor of ones. The output also gives the shape of every node, for the caller to check.
