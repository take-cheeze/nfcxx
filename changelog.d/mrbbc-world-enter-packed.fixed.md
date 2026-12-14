- mrbbc: `--world-enter`'s hook unpacks the count and the keyword flag from a method's packed word itself, so a method
  function that does not unpack them (an accessor's) no longer names an undeclared register.
