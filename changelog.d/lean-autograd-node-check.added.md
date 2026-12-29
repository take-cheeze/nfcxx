- lean: `onnx_autograd_check` (`lean/AutogradCheck.lean`, `tests/lean-pathb/autograd/nodes.sh`, in the `lean` workflow) runs
  the ONNX nodes `Autograd/Emit.lean` writes for a gradient and the instructions of the proved sweep they are written from,
  over the integers, and wants the gradients equal entry by entry: the emitter is outside `backward_correct`, and until now
  only the written answers held it. 12 seeded emitter bugs are caught by it (`tests/lean/mutants`, outcome `nodes`); four
  cases were added for code none reached (`onnx_avgpool_pads`, `onnx_broadcast_middle`, `sym_broadcast_middle`,
  `onnx_reciprocal`). `lean/Spec/README.md`, "The emitted nodes against the proved gradient".
