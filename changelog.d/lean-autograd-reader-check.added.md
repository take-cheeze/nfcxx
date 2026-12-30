- lean: `onnx_autograd_check` also checks the way in. Each ONNX node of the caller is run as ONNX defines its operator (50
  operators, over the integers) and must give the value the program `Autograd/{Onnx,Text}.lean` made of it has under that name:
  the readers are outside `backward_correct`, and until now only the written answers held them. 13 of 14 seeded reader bugs
  are caught by it (`tests/lean/mutants`, outcome `read`); the other one makes the proved shape check refuse the program.
  Eleven ONNX cases added for rules no case in that form reached (`Conv`, pools, the normalizations, activations, extremes,
  reshapes, counting from the end). `lean/Spec/README.md`, "The two ends against the proved middle".
