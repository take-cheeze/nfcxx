- mrbbc lowering: a call without a receiver of a Kernel function that falls back to the builtin (`sleep`, `rand`, `loop`,
  `catch`, ...) now runs the method the lookup finds when that method is a native one or another module's of a World. The
  lookup was made, but only the module's own methods were called after it, so a World's `Kernel#sleep` defined by one load (a
  host's green threads) was skipped by every later load: the call gave nil and never slept or yielded.
