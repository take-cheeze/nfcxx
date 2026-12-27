- mrbbc: method lookups no longer drive each other out of the lookup cache, the method that a `super` goes on to is kept, and a method name
  given as a String is found as fast as a Symbol. With the collector's changes a warm round of Discourse's pages takes 21% less time.
