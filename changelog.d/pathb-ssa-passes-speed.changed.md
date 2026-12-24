- Path B: the SSA stage takes about 10% to 15% less time and QBE 10% to 35% less in large parts, with the same output. QBE's phi
  placement, liveness and instruction selection no longer walk the whole function per temporary or per block, the e-graph skips rebuilds
  and facts that change nothing, and a global's data is made once.
