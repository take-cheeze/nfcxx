- nfcast-js: a typed array's key that is a number's text without being an index (`ta[-1]`, `ta[1.5]`, `ta["-0"]`,
  `ta.NaN`) is an element the array has not: a read is `undefined` without a look at the prototypes, a write converts
  the value and stores nothing, `in` is false. They were kept as ordinary properties. 20 more files of test262's
  `built-ins/TypedArrayConstructors/internals` pass.
