- Path B: the SSA conversion numbers its blocks and variables and keeps its tables in arrays, the emitter asks what it needs of a whole
  function in one walk, and no form is copied between the phases of the SSA stage. The stage takes 25% to 35% less time in large parts,
  with the same output.
