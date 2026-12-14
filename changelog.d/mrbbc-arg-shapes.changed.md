- mrbbc (`tools/mrbbc`): a self call with a literal block, or to a method with a `&blk` or rest parameter, is a direct call
  of the method's function under the same proof as `--direct-static-sends`, now on by default (no flag). A splat call and a
  call with an explicit receiver stay on dispatch.
