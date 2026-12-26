- mrbbc: a large long-running program finds its methods faster. The runtime's method table holds 131072 lookups on a 64-bit hosted
  target, two to a place, and also those of long missing names, of `super` into a core class and of an extended object. A collection
  takes out only the entries that name something it frees, and the first `extend` of an object no longer makes every call site look
  again. Compiled patterns are given up when no Regexp has them, so a program that starts with thousands does not compile the later
  ones again at each use. The pages of a warm Discourse take a third less time.
- mrbbc (C extensions): the dispatcher of the calls an extension makes by name looks at the name's length first, not at each of its
  names in turn.
