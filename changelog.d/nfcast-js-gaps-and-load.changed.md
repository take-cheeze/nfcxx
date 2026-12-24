- nfcast-js: more of the language and less time. New: JSON and text modules (`with { type: "json" }`), immutable
  ArrayBuffers, the legacy `RegExp.$1` properties, `arguments` mapped to a sloppy function's parameters, variables that a
  direct `eval` declares in its caller, `super()` in an arrow function, a jump out of `finally` dropping the pending return
  value, destructuring targets evaluated before the values, class elements in the specified order, and many early errors.
  test262: 45,252 of 54,110 files (83.6%, from 81.6%; quickjs-ng passes 83.2%). Scripts load about 40% faster, `sort` by
  `(a, b) => a - b` is native, and property writes, array walks, templates, `join` and number text take fewer steps: on 18
  micro-benchmarks it takes about 0.75 of quickjs-ng's time.
