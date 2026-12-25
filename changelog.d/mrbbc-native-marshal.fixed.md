- mrbbc: `Marshal.dump` and `Marshal.load` call a native gem's (mruby-marshal's) when it defines them; the runtime's own,
  which takes plain data only, was called instead.
