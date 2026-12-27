- mrbbc: a call site that sees several classes, or a core class's value with a method of the program (`present?`, `as_json`), no longer
  looks the method up at each change of class. With a faster mark phase a warm round of Discourse's pages takes about 20% less time.
