- mrbbc lowers `Comparable` for a program's classes: a class that includes it and defines `<=>` gets `<`, `<=`, `>`, `>=`
  and `==`, with CRuby's `comparison of A with B failed` for a `<=>` that answers nil.
