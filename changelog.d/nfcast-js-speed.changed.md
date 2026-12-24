- nfcast-js (`lib/ast/js`) is faster and covers more of the language. Against the quickjs-ng that rpg-maker-clone pins,
  the geometric mean of 18 micro-benchmarks went from 2.6 times slower to 1.4: number operators, fused compare-and-branch
  and `i++`, inline property reads and writes, cached globals, strings joined lazily when appended to (20,000 appends to a
  600 KB string: 2.1 s to 42 ms), a compiled-pattern cache and a first-character filter for regular expressions, and a
  parser that no longer measures every keyword it compares (start-up 153M to 87M instructions), direct calls of the
  callbacks of the built-ins written in JavaScript, a for-of over a generator without result objects (6.5 times slower
  to 2.1), and stores to an array's holes and end made in place. New built-ins: `Math.sumPrecise`, `JSON.rawJSON`,
  `String.raw`, `Object.getOwnPropertyDescriptors`, `Map.groupBy`, `Math.asinh` / `acosh` / `atanh`,
  `Number.prototype.toExponential`, Atomics (one agent), `Uint8Array` to and from base64 and hex, `GeneratorFunction` /
  `AsyncFunction` / `AsyncGeneratorFunction`, `arguments.callee`, the `import.defer(x)` and `import.source(x)` calls;
  `Error.prototype.stack` is an accessor, and accessors and computed-key methods have their specified names. test262:
  More early errors (a lexical declaration where only a statement may stand, strict `eval` / `arguments` and
  `import.meta` as destructuring targets, a unary operator before `**`, private names outside a class), regular
  expression modifiers (`(?i:...)`), array methods that follow `Symbol.species` and `Symbol.isConcatSpreadable`. test262:
  43,437 of 54,110 files (80.3%, from 77.7%).
- nfcast-js: the evaluator remembers where an object kept a named property, converts the operands of the bit operators in
  its loop, stores numbers to typed arrays there, and fuses the commonest instruction pairs. On `tests/nfcast-js/bench`
  (new: three programs timed against Node.js and other engines) an integer kernel goes from 4.2 s to about 3 s;
  quickjs-ng takes 2.0 s. `docs/notes/nfcast-js.md`, "Speed".
