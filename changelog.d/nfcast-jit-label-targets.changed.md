- nfcast JIT: the encoder knows which labels are jump targets (from the first pass of the register allocation, checked against the
  second), so it leaves out the reload of a value just stored at a statement boundary no jump lands on, and it drops a jump to the
  next instruction (about 19% on a loop that branches on the value it just computed).
