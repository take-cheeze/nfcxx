- C++ to Veryl: loop flattening also takes an inner loop that may run no times, or fewer than what follows it needs, by
  idle iterations. A kernel with such a triangular loop takes 127 cycles (floor 120, before 215); the MNIST classifier with 8
  products a cycle 3247 (before 3355). At 81 MHz that classifier depends on its placement; 72 MHz passed all 10000 images.
