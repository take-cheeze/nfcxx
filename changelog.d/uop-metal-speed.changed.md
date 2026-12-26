- The Metal back end (`render_metal`) is within some 10% of MPS on large matmuls, where it took 1.7 times as long: 4096 x 4096 x 4096 in 44 ms
  instead of 70 on an M4. Matrix-vector products are as fast as MPS's. A softmax is one kernel, and so is an attention, which takes 1.6 ms
  instead of 4.2 for 12 heads and 1024 tokens (`docs/notes/uop-metal.md`).
- An output of `render_metal` that is a reshape of a stored node is written in place; it was copied by a kernel.
