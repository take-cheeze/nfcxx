- Borrow checker: fewer false reports on valid C++. `x.~X(); new (&x) X(n);` is no `double-drop`; a pointer to an element of a `vector`, `map` or
  `list` follows it through a move or a swap to the new owner (and is reported when that dies or grows); two tests of the same unchanged local or
  member (`if (c) p = &k; ... if (c) use(p);`), and state kept across the rounds of a loop, no longer give errors on paths that no run takes.
