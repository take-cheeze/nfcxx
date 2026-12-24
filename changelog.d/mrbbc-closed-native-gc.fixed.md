- mrbbc: `--closed-native` keeps a member that the runtime makes at each read (`Float::INFINITY`, `File::SEPARATOR`) alive through
  the garbage collections. It was freed after the next definition of a method, and another object took its place.
