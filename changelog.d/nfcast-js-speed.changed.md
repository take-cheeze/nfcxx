- nfcast-js (`lib/ast/js`) is faster and covers more of the language. Against the quickjs-ng that rpg-maker-clone pins,
  the geometric mean of 18 micro-benchmarks went from 2.7 times slower to 1.6: number operators, fused compare-and-branch
  and `i++`, inline property reads and writes, cached globals, strings joined lazily when appended to (20,000 appends to a
  600 KB string: 2.1 s to 42 ms), a compiled-pattern cache and a first-character filter for regular expressions, and a
  parser that no longer measures every keyword it compares (start-up 153M to 87M instructions). New built-ins:
  `String.raw`, `Object.getOwnPropertyDescriptors`, `Map.groupBy`, `Math.asinh` / `acosh` / `atanh`,
  `Number.prototype.toExponential`, Atomics (one agent), `Uint8Array` to and from base64 and hex, `GeneratorFunction` /
  `AsyncFunction` / `AsyncGeneratorFunction`, `arguments.callee`, the `import.defer(x)` and `import.source(x)` calls;
  `Error.prototype.stack` is an accessor, and accessors and computed-key methods have their specified names. test262:
  42,914 of 54,110 files (79.3%, from 77.7%).
