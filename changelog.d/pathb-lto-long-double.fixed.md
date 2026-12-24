- `-flto` on Path B, every target with `long double` thunks: a program that calls a function with a `long double` parameter or result
  no longer fails to link with an undefined reference to it.
- Slim objects: a unit with GNU vector helpers no longer turns off the internal definitions and the archive members of the link, and a
  variadic function that is only called with a `long double` is taken from its archive.
