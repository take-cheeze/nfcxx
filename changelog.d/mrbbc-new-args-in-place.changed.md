- mrbbc: `Klass.new` without keywords passes its registers as `initialize`'s argument vector, the instance made into
  the receiver's register, instead of copying them into a vector of its own; `initialize`'s value goes to a slot the
  function's news share.
