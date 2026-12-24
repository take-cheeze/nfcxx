- `-flto` on Path B left out every C++ unit that includes `<iostream>`, for libstdc++'s file-scope `asm(".globl ...")`. Such units
  are merged now (a program of two units with nlohmann/json is a third smaller), and the code of a large one is generated in
  parts also without `-flto`.
