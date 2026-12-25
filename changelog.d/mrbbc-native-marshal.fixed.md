- mrbbc: `Marshal.dump` and `Marshal.load` call the method a native gem (mruby-marshal) or a gem's Ruby defines on
  `Marshal`; the runtime's own, which takes plain data only, was called instead.
