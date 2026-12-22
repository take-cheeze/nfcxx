- nfcast: a count build (`-DNFCAST_COUNT_NODES`) writes how often each Lua line ran, from the AST and the bytecode interpreter, to
  `NFCAST_COUNT_LINES=FILE` in callgrind's format, which `prof2sql` imports and `complexity` fits against the input size.
