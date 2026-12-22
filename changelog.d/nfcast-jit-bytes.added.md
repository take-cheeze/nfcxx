- nfcast: the JIT's count file (`NFCAST_JIT_COUNT`) also has the table and global bytes each line of a compiled loop reads and
  writes, with the meaning of the interpreters' line counts, so `complexity` fits them. A count run (`NFCAST_JIT_COUNT`, or
  `NFCAST_COUNT_LINES` in a count build) keeps compiled code that counts nothing from taking work over: the C tier, and under
  `NFCAST_COUNT_LINES` the JIT too.
