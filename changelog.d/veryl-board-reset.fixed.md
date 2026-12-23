- C++ to Veryl on the Tang Nano 20K: the board harness resets synchronously, so nextpnr no longer times paths through the
  reset. The ONNX models now meet 81 MHz (72 before), and `matmul`, `fir` and `dot` also run at 99 MHz.
