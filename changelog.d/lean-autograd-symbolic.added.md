- Proved autograd: symbolic dimensions (`input x N 16`, `N*L`). `backward` commutes with renaming dimensions
  (`backward_mapDims`), `wfProgS` is a shape check of the symbolic program that implies `wfProg` in every run
  (`wfProgS_sound`), and `backward_correct_sym` states the gradient right for every assignment of sizes. Table-based
  instructions (convolution, pooling) take a symbolic batch but refuse symbolic channel and spatial sizes.
  docs/notes/lean-pathb.md, "Symbolic dimensions".
