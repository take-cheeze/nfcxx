- nfcast-js (`lib/ast/js`): top-level `let`, `const` and `class` are the scripts' own scope instead of properties of the
  global object; the `v` flag, duplicate named groups and Unicode-wide case-insensitive matching in regular expressions;
  `toUpperCase` / `toLowerCase` for every script and `String.prototype.normalize` (with naraku's tables); `import defer`;
  array `length` rules; names for functions under computed keys. Fixed: `for await` never closed its iterator when left
  early, a regular expression with a quote inside a template literal's `${}` did not parse, `for (await using ...)` at a
  module's top level crashed, and an endless iterator or a huge array or string aborted the process instead of raising a
  RangeError. A direct `eval` at one place compiles each source once, calls and dispatch are cheaper: 18 micro-benchmarks
  against quickjs-ng went from 1.4 times slower to 1.1 (1.3 without the `eval` one). test262: 44,144 of 54,110 files
  (81.6%, from 80.3%); `test262.py` runs in 2.5 minutes instead of 17.
